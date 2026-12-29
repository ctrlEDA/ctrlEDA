#include "ctrleda/drc/Drc.h"

#include "ctrleda/core/BoardShape.h"
#include "ctrleda/core/Length.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <tuple>
#include <map>
#include <tuple>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/CustomRules.h"
#include "MoreChecks.h"

namespace ctrleda::drc {
namespace {

using core::CopperItem;
using core::Point;
using core::Shape;
using core::Vec2;

// Measured gaps are compared with a tolerance of one nanometre, the
// resolution of the board, so a gap that is exactly the rule passes.
constexpr double kTolerance = 1.0;
// What a clearance may fall short by and still pass, in nanometres (0.005 mm, as in KiCad).
constexpr double kClearanceSlack = 5000.0;

std::string mm(double nanometres) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.3f mm", nanometres / 1e6);
    return buffer;
}

Point centreOf(const Shape& shape) {
    return {static_cast<core::Coord>(std::llround((shape.min().x + shape.max().x) / 2)),
            static_cast<core::Coord>(std::llround((shape.min().y + shape.max().y) / 2))};
}

// A drawing as the shapes it covers: its strokes, and its inside when it is filled.
std::vector<Shape> shapesOf(const core::PlacedGraphic& placed) {
    const core::FootprintGraphic& graphic = *placed.graphic;
    using Kind = core::FootprintGraphic::Kind;
    const double half = static_cast<double>(graphic.width) / 2;
    std::vector<Shape> shapes;
    std::vector<Vec2> path;
    for (const Point p : placed.points) path.push_back(core::toVec(p));
    if (graphic.kind == Kind::Circle && !path.empty()) {
        const double radius = static_cast<double>(graphic.radius);
        if (graphic.filled) return {Shape::circle(path[0], radius + half)};
        const Vec2 centre = path[0];
        path.clear();
        for (int i = 0; i < 48; ++i) path.push_back({centre.x + radius * std::cos(i * 3.14159265358979323846 / 24), centre.y + radius * std::sin(i * 3.14159265358979323846 / 24)});
    } else if (graphic.kind == Kind::Polygon && graphic.filled && path.size() >= 3) {
        shapes.push_back(Shape::polygon(path));
    }
    const bool ring = graphic.kind == Kind::Circle || graphic.kind == Kind::Polygon;
    for (std::size_t i = ring ? 0 : 1; i < path.size(); ++i) shapes.push_back(Shape::capsule(path[ring ? (i + path.size() - 1) % path.size() : i - 1], path[i], half));
    return shapes;
}

Point between(const Shape& a, const Shape& b) {
    const Point p = centreOf(a);
    const Point q = centreOf(b);
    return {(p.x + q.x) / 2, (p.y + q.y) / 2};
}

bool boxesNear(const Shape& a, const Shape& b, double gap) {
    return a.min().x - gap <= b.max().x && b.min().x - gap <= a.max().x &&
           a.min().y - gap <= b.max().y && b.min().y - gap <= a.max().y;
}

// The pairs i < j whose boxes (`low` to `high` across x, `lowY` to `highY` up) come within `reach` of each other, in the order two
// nested loops over i and j would give them. On a large board - a panel of several - most pairs lie far apart;
// sorted by x only the near ones are looked at, and the findings come out as before. `wanted` leaves out pairs nothing is
// asked of (two pieces of one net, of which a pour has very many) before they are kept and sorted.
template <typename Wanted>
std::vector<std::pair<std::size_t, std::size_t>> pairsNearInX(const std::vector<double>& low, const std::vector<double>& high, double reach,
                                                              const std::vector<double>& lowY, const std::vector<double>& highY, const Wanted& wanted, bool turned = false) {
    // Along the way in which the boxes are short fewer of them lie beside each other: the rows of a pour are long across.
    double wide = 0, tall = 0;
    for (std::size_t i = 0; !turned && i < low.size(); ++i) wide += std::max(0.0, high[i] - low[i]), tall += std::max(0.0, highY[i] - lowY[i]);
    if (wide > tall) return pairsNearInX(lowY, highY, reach, low, high, wanted, true);
    std::vector<std::size_t> order(low.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return low[a] < low[b] || (low[a] == low[b] && a < b); });
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (std::size_t k = 0; k < order.size(); ++k) {
        const std::size_t a = order[k];
        for (std::size_t m = k + 1; m < order.size() && low[order[m]] <= high[a] + reach; ++m) {
            const std::size_t b = order[m];
            if (lowY[b] - reach > highY[a] || lowY[a] - reach > highY[b]) continue;  // apart up and down
            if (wanted(a, b)) pairs.emplace_back(std::min(a, b), std::max(a, b));
        }
    }
    std::sort(pairs.begin(), pairs.end());
    return pairs;
}

// A drilled hole: of a via, of a pad with or without copper.
struct Hole {
    Point at;
    double radius = 0;
    int footprint = -1;  // -1: a via
    std::string name;
    int first = 0, last = -1;  // the copper layers it is drilled through; last -1: the whole board
    Point to{};          // a slot runs from `at` to `to`; a round hole has to == at
    bool slot = false;
    bool meets(const Hole& other) const { return last < 0 || other.last < 0 || (first <= other.last && other.first <= last); }
};

std::vector<Hole> drilledHoles(const core::Board& board) {
    std::vector<Hole> holes;
    for (std::size_t v = 0; v < board.vias.size(); ++v) {
        if (core::viaIsMicro(board, board.vias[v])) continue;   // made by a laser, one on another when it must be
        holes.push_back({board.vias[v].position, static_cast<double>(board.vias[v].drill) / 2, -1, "via " + std::to_string(v)});
        holes.back().to = board.vias[v].position;
        if (!core::viaIsThrough(board, board.vias[v])) {
            holes.back().first = core::viaFirstLayer(board, board.vias[v]);
            holes.back().last = core::viaLastLayer(board, board.vias[v]);
        }
    }
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        for (const core::Pad& pad : board.footprints[f].pads) {
            if (pad.drill > 0) {
                const core::PadHole hole = core::padHole(board.footprints[f], pad);
                holes.push_back({hole.a, static_cast<double>(hole.width) / 2, static_cast<int>(f),
                                 "the hole of " + board.footprints[f].reference + "." + pad.name});
                holes.back().to = hole.b;
                holes.back().slot = hole.slot();
            }
        }
    }
    return holes;
}

// The room a part takes on its side of the board: the box around its courtyard, turned with the part.
struct Courtyard {
    int footprint = -1;
    bool back = false;
    Vec2 corners[4];
    // The courtyard as it is drawn, when its lines close into one ring: an L-shaped part takes an
    // L-shaped room. Empty when only the box is known.
    std::vector<Vec2> outline;
    bool open = false;   // its lines do not close: only the box round them is known
};

std::vector<Courtyard> courtyards(const core::Board& board) {
    std::vector<Courtyard> result;
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        const core::Footprint& footprint = board.footprints[f];
        for (bool far : {false, true}) {
            double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
            const auto include = [&](Point p, double reach) {
                minX = std::min(minX, static_cast<double>(p.x) - reach);
                minY = std::min(minY, static_cast<double>(p.y) - reach);
                maxX = std::max(maxX, static_cast<double>(p.x) + reach);
                maxY = std::max(maxY, static_cast<double>(p.y) + reach);
            };
            for (const core::FootprintGraphic& graphic : footprint.graphics) {
                if (graphic.layer != core::DrawLayer::Courtyard || graphic.back != far) {
                    continue;
                }
                switch (graphic.kind) {
                    case core::FootprintGraphic::Kind::Line: include(graphic.a, 0); include(graphic.b, 0); break;
                    case core::FootprintGraphic::Kind::Arc:
                        for (Point p : core::graphicPath(graphic)) include(p, 0);
                        break;
                    case core::FootprintGraphic::Kind::Circle: include(graphic.a, static_cast<double>(graphic.radius)); break;
                    case core::FootprintGraphic::Kind::Polygon:
                        for (Point p : graphic.points) include(p, 0);
                        break;
                    default: break;
                }
            }
            if (minX > maxX) {
                continue;
            }
            Courtyard yard;
            yard.footprint = static_cast<int>(f);
            yard.back = (footprint.side == core::Side::Back) != far;
            const double xs[4] = {minX, maxX, maxX, minX}, ys[4] = {minY, minY, maxY, maxY};
            for (int i = 0; i < 4; ++i) {
                yard.corners[i] = core::toVec(core::footprintPoint(
                    footprint, {static_cast<core::Coord>(std::llround(xs[i])), static_cast<core::Coord>(std::llround(ys[i]))}));
            }
            // The ring itself: one polygon, or lines that follow one another back to the start.
            std::vector<Point> ring;
            std::vector<std::pair<Point, Point>> lines;
            int polygons = 0, others = 0;
            for (const core::FootprintGraphic& graphic : footprint.graphics) {
                if (graphic.layer != core::DrawLayer::Courtyard || graphic.back != far) continue;
                if (graphic.kind == core::FootprintGraphic::Kind::Polygon && graphic.points.size() >= 3) {
                    ring = graphic.points;
                    ++polygons;
                } else if (graphic.kind == core::FootprintGraphic::Kind::Line) {
                    lines.push_back({graphic.a, graphic.b});
                } else if (graphic.kind == core::FootprintGraphic::Kind::Arc) {
                    // A round corner of the ring: the short lines it is made of.
                    const std::vector<Point> path = core::graphicPath(graphic);
                    for (std::size_t i = 1; i < path.size(); ++i) lines.push_back({path[i - 1], path[i]});
                } else {
                    ++others;
                }
            }
            if (polygons == 0 && others == 0 && lines.size() >= 3) {
                const auto same = [](Point a, Point b) { return std::abs(a.x - b.x) <= 1000 && std::abs(a.y - b.y) <= 1000; };
                std::vector<char> used(lines.size(), 0);
                ring = {lines[0].first, lines[0].second};
                used[0] = 1;
                for (std::size_t step = 1; step < lines.size(); ++step) {
                    bool found = false;
                    for (std::size_t k = 0; k < lines.size() && !found; ++k) {
                        if (used[k]) continue;
                        if (same(lines[k].first, ring.back())) {
                            ring.push_back(lines[k].second);
                        } else if (same(lines[k].second, ring.back())) {
                            ring.push_back(lines[k].first);
                        } else {
                            continue;
                        }
                        used[k] = 1;
                        found = true;
                    }
                    if (!found) break;
                }
                const bool closed = ring.size() == lines.size() + 1 && same(ring.front(), ring.back());
                if (closed) {
                    ring.pop_back();
                } else {
                    ring.clear();
                }
                yard.open = !closed;
            } else if (polygons == 0 && lines.empty() && others == 1) {
                // A round part has a round courtyard.
                for (const core::FootprintGraphic& graphic : footprint.graphics) {
                    if (graphic.layer != core::DrawLayer::Courtyard || graphic.back != far || graphic.kind != core::FootprintGraphic::Kind::Circle) continue;
                    for (int i = 0; i < 48; ++i) {
                        ring.push_back({graphic.a.x + core::toCoord(static_cast<double>(graphic.radius) * std::cos(i * 3.14159265358979323846 / 24)),
                                        graphic.a.y + core::toCoord(static_cast<double>(graphic.radius) * std::sin(i * 3.14159265358979323846 / 24))});
                    }
                }
            } else if (polygons != 1 || others != 0 || !lines.empty()) {
                yard.open = polygons == 0 && others == 0;
                ring.clear();
            }
            for (Point p : ring) yard.outline.push_back(core::toVec(core::footprintPoint(footprint, p)));
            result.push_back(yard);
        }
    }
    return result;
}

// How far two turned boxes are apart; negative when they overlap (by how deep).
double boxGap(const Courtyard& a, const Courtyard& b) {
    double gap = -1e300;
    for (const Courtyard* box : {&a, &b}) {
        for (int i = 0; i < 4; ++i) {
            const Vec2 p = box->corners[i], q = box->corners[(i + 1) % 4];
            const double length = std::hypot(q.x - p.x, q.y - p.y);
            if (length < 1) {
                continue;
            }
            const double nx = (q.y - p.y) / length, ny = -(q.x - p.x) / length;
            double aMin = 1e300, aMax = -1e300, bMin = 1e300, bMax = -1e300;
            for (int k = 0; k < 4; ++k) {
                const double pa = a.corners[k].x * nx + a.corners[k].y * ny, pb = b.corners[k].x * nx + b.corners[k].y * ny;
                aMin = std::min(aMin, pa); aMax = std::max(aMax, pa);
                bMin = std::min(bMin, pb); bMax = std::max(bMax, pb);
            }
            gap = std::max(gap, std::max(bMin - aMax, aMin - bMax));
        }
    }
    return gap;
}

// How far two courtyards are apart; negative when one reaches into the other. By their rings when
// they are known, else by their boxes.
double yardGap(const Courtyard& a, const Courtyard& b) {
    const double boxes = boxGap(a, b);
    if (a.outline.empty() && b.outline.empty()) {
        return boxes;
    }
    const auto ring = [](const Courtyard& yard) {
        return yard.outline.empty() ? std::vector<Vec2>(yard.corners, yard.corners + 4) : yard.outline;
    };
    const std::vector<Vec2> one = ring(a), two = ring(b);
    const double apart = core::distance(Shape::polygon(one), Shape::polygon(two));
    if (apart > 0) {
        return apart;
    }
    // They touch or overlap. Overlap: a corner of one well inside the other, or edges that cross.
    const auto inside = [](Vec2 p, const std::vector<Vec2>& of) {
        if (core::distance(p, Shape::polygon(of)) > 0) return false;
        double edge = 1e300;
        for (std::size_t i = 0; i < of.size(); ++i) edge = std::min(edge, core::pointSegmentDistance(p, of[i], of[(i + 1) % of.size()]));
        return edge > 1000;
    };
    for (Vec2 p : one) {
        if (inside(p, two)) return std::min(boxes, -2000.0);
    }
    for (Vec2 p : two) {
        if (inside(p, one)) return std::min(boxes, -2000.0);
    }
    // No corner inside: they overlap when the middle of an edge of one lies well inside the other (a cross).
    for (const auto* pair : {&one, &two}) {
        const std::vector<Vec2>& from = *pair;
        const std::vector<Vec2>& other = pair == &one ? two : one;
        for (std::size_t i = 0; i < from.size(); ++i) {
            const Vec2 p = from[i], q = from[(i + 1) % from.size()];
            for (double t : {0.25, 0.5, 0.75}) {
                if (inside({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t}, other)) return std::min(boxes, -2000.0);
            }
        }
    }
    return 0;  // they only touch
}

}  // namespace

std::vector<CourtyardClash> courtyardClashes(const core::Board& board) {
    const std::vector<Courtyard> yards = courtyards(board);
    std::vector<char> clashes(yards.size(), 0);
    for (std::size_t i = 0; i < yards.size(); ++i) {
        for (std::size_t j = i + 1; j < yards.size(); ++j) {
            if (yards[i].back != yards[j].back || yards[i].footprint == yards[j].footprint) {
                continue;
            }
            // The ring of a courtyard lies in its box: boxes apart, rooms apart. Most pairs end here, without
            // the rings being compared.
            if (boxGap(yards[i], yards[j]) > 0) {
                continue;
            }
            if (yardGap(yards[i], yards[j]) < -1000) {  // more than a micrometre deep
                clashes[i] = clashes[j] = 1;
            }
        }
    }
    std::vector<CourtyardClash> result;
    for (std::size_t i = 0; i < yards.size(); ++i) {
        if (!clashes[i]) continue;
        CourtyardClash clash;
        clash.footprint = yards[i].footprint;
        clash.back = yards[i].back;
        for (int k = 0; k < 4; ++k) clash.corners[k] = yards[i].corners[k];
        result.push_back(clash);
    }
    return result;
}

const std::vector<CheckType>& checkTypes() {
    using core::Severity;
    static const std::vector<CheckType> types = {
        {"short", "Copper of two nets touches", Severity::Error},
        {"clearance", "Copper of two nets is closer than the clearance", Severity::Error},
        {"unconnected", "Pads of one net are not joined", Severity::Error},
        {"edge_clearance", "Copper is too close to the board edge", Severity::Error},
        {"outside_board", "Copper lies outside the board", Severity::Error},
        {"open_outline", "Lines on Edge.Cuts do not close into an outline", Severity::Error},
        {"hole_clearance", "Copper is too close to a hole without copper", Severity::Error},
        {"track_width", "A track is narrower than the minimum", Severity::Error},
        {"via_drill", "A via drill is smaller than the minimum", Severity::Error},
        {"via_diameter", "A via is smaller than the minimum", Severity::Error},
        {"annular_ring", "Too little copper is left around a drilled hole", Severity::Error},
        {"via_span", "A blind or buried via joins layers the maker does not drill", Severity::Error},
        {"back_drill", "A back drill is not wider than the hole, takes away copper that is needed or runs into other copper", Severity::Error},
        {"hole_size", "A pad hole is smaller than the minimum", Severity::Error},
        {"hole_to_hole", "Two drilled holes are too close", Severity::Error},
        {"courtyard_overlap", "Two parts stand in each other's room", Severity::Error},
        {"silk_over_pad", "Silkscreen runs over a pad", Severity::Warning},
        {"silk_text_over_pad", "The reference or value of a part is printed over a pad", Severity::Ignore},
        {"silk_text_overlap", "Two texts on the silkscreen are printed over each other", Severity::Ignore},
        {"silk_text_over_drawing", "A text on the silkscreen is printed over a line or shape of the silkscreen", Severity::Ignore},
        {"dangling_track", "A track ends on nothing", Severity::Warning},
        {"keepout", "A track or via is in an area where copper is not allowed", Severity::Error},
        {"keepout_part", "A part stands in an area where parts are not allowed", Severity::Error},
        {"diff_pair_skew", "The two nets of a differential pair differ too much in length", Severity::Warning},
        {"length_group", "A net of a length group is not as long as the group asks", Severity::Warning},
        {"diff_pair_gap", "The two tracks of a differential pair do not keep their gap", Severity::Warning},
        {"diff_pair_uncoupled", "The two tracks of a differential pair run apart for too long", Severity::Warning},
        {"impedance", "Tracks of a net do not have the impedance its class asks for", Severity::Warning},
        {"coplanar", "No ground is poured beside a track whose class asks for a coplanar gap", Severity::Warning},
        {"mask_bridge", "The strip of solder mask between two pads is thinner than the maker can leave", Severity::Warning},
        {"missing_mpn", "A part that is placed has no manufacturer part number (field mpn)", Severity::Ignore},
        {"mpn_not_offered", "No supplier's offer kept with the board is for the part, or none has it in stock", Severity::Ignore},
        {"missing_manufacturer", "A part that is placed names no manufacturer (field manufacturer)", Severity::Ignore},
        {"missing_supplier", "A part that is placed has no supplier part number (field supplier_pn)", Severity::Ignore},
        {"mpn_conflict", "The same manufacturer part number stands at parts of different value or footprint", Severity::Warning},
        {"paste_ratio", "The opening in the paste stencil is too small for the paste to leave it", Severity::Warning},
        {"paste_aspect", "The opening in the paste stencil is too narrow for the thickness of the stencil", Severity::Warning},
        {"paste_outside", "The paste opening reaches beyond its pad", Severity::Ignore},
        {"creepage", "The way along the surface between copper of two nets is shorter than a rule asks", Severity::Error},
        {"physical_clearance", "Two things are closer than a rule asks", Severity::Error},
        {"disallowed", "Something is where a rule does not allow it", Severity::Error},
        {"assertion", "What a rule says must be true is not", Severity::Error},
        {"rule_text", "The rules with conditions cannot be read", Severity::Error},
        {"via_count", "A net has more vias than a rule allows", Severity::Warning},
        {"length", "A net is shorter or longer than a rule asks", Severity::Error},
        {"skew", "Nets of a rule differ too much in length", Severity::Error},
        {"track_angle", "Two tracks meet at an angle a rule does not allow", Severity::Error},
        {"track_segment", "A piece of a track is shorter or longer than a rule asks", Severity::Error},
        {"dangling_via", "A via joins nothing, or copper on one layer only", Severity::Warning},
        {"zone_no_net", "A copper pour has no net", Severity::Warning},
        {"zones_overlap", "Two pours of different nets overlap with the same priority", Severity::Warning},
        {"starved_thermal", "Too few spokes join a pad to its pour", Severity::Error},
        {"connection_width", "Poured copper has a place narrower than the minimum", Severity::Warning},
        {"text_height", "A text is smaller or larger than the rules ask", Severity::Warning},
        {"text_thickness", "The strokes of a text are thinner or thicker than the rules ask", Severity::Warning},
        {"text_mirrored", "A text on the silkscreen is written mirrored", Severity::Warning},
        {"text_on_edge", "A text is on the layer Edge.Cuts", Severity::Warning},
        {"unresolved_variable", "A text has a variable nothing gives a value", Severity::Error},
        {"silk_edge", "Silkscreen runs over the edge of the board", Severity::Warning},
        {"duplicate_footprint", "Two footprints have the same reference", Severity::Warning},
        {"missing_courtyard", "A footprint has no courtyard", Severity::Ignore},
        {"missing_footprint", "A part of the schematic is not on the board", Severity::Ignore},
        {"extra_footprint", "A footprint is not in the schematic", Severity::Ignore},
        {"hole_clearance_own", "A pad is closer to a hole without copper of its own footprint than the clearance", Severity::Warning},
        {"outline_crossing", "The outline of the board or an opening in it crosses itself or another", Severity::Error},
        {"note_error", "A text on the board says ${DRC_ERROR ...}", Severity::Error},
        {"note_warning", "A text on the board says ${DRC_WARNING ...}", Severity::Warning},
        {"hole_in_courtyard", "A plated hole of one part stands in the room of another", Severity::Error},
        {"bare_hole_in_courtyard", "A hole without copper stands in the room of another part", Severity::Error},
        {"courtyard_open", "The courtyard of a footprint is not a closed line", Severity::Warning},
        {"padstack", "A pad for a hole has no hole, or a hole that takes all its copper", Severity::Warning},
        {"isolated_copper", "A piece of a pour is joined to nothing of its net", Severity::Warning},
        {"micro_via_core", "A micro via goes through a core", Severity::Warning},
        {"micro_via_span", "A micro via goes through more than one dielectric", Severity::Warning},
        {"track_off_centre", "A track ends in a via but not at its middle", Severity::Ignore},
        {"hole_aspect", "A hole is too deep for its diameter", Severity::Error},
        {"via_stack", "More micro vias stand on each other than a rule allows", Severity::Error},
        {"line_width", "A drawn line is thinner or thicker than a rule asks", Severity::Warning},
        {"net_conflict", "A pad is on another net than in the schematic", Severity::Ignore},
        {"chain_length", "A chain of nets is longer or shorter than a rule allows", Severity::Error},
        {"chain_stub", "What branches off a chain of nets is longer than a rule allows", Severity::Error},
        {"chain_return_path", "A chain of nets runs where the copper a rule asks for is missing", Severity::Error},
        {"chain_profiles", "The nets of a chain have different tuning profiles", Severity::Warning},
        {"tuning_profile_missing", "A net class names a tuning profile the board does not have", Severity::Warning},
        {"tuning_profile_width", "A track is not as wide as its tuning profile says", Severity::Ignore},
        {"copper_sliver", "Copper runs out into a sharp point that may come loose", Severity::Warning},
        {"footprint_type", "A footprint says it is soldered on the surface or through holes, and its pads say otherwise", Severity::Ignore},
    };
    return types;
}

core::Severity severityOf(const core::Board& board, const std::string& type) {
    const auto set = board.rules.severity.find(type);
    if (set != board.rules.severity.end()) {
        return set->second;
    }
    for (const CheckType& known : checkTypes()) {
        if (type == known.type) {
            return known.severity;
        }
    }
    return core::Severity::Error;
}

int Report::errors() const {
    return static_cast<int>(std::count_if(violations.begin(), violations.end(), [](const Violation& v) { return v.severity == core::Severity::Error; }));
}

int Report::warnings() const {
    return static_cast<int>(std::count_if(violations.begin(), violations.end(), [](const Violation& v) { return v.severity == core::Severity::Warning; }));
}

Report check(const core::Board& board) {
    Report report;
    const auto add = [&](const char* type, const std::string& message, Point at, int layer, double actualMm, double requiredMm) {
        Violation violation;
        violation.type = type;
        violation.message = message;
        violation.at = at;
        violation.layer = layer;
        violation.actualMm = actualMm;
        violation.requiredMm = requiredMm;
        report.violations.push_back(violation);
    };
    const std::vector<CopperItem> items = core::collectCopper(board);
    // Rules with conditions stand in place of the limits below.
    const core::CustomRules& custom = core::customRulesOf(board);
    // What a finding says of the rule it comes from: the weight of the rule is found by it at the end.
    const auto byRule = [](const core::RuleConstraint* rule) { return rule ? " (rule " + rule->rule + ")" : std::string(); };
    const core::RuleConstraint* limit = nullptr;   // the one limited() found last
    const auto limited = [&](const char* type, const core::RuleItem& item, double usual) {
        const core::RuleConstraint* rule = limit = custom.find(board, type, item);
        return rule && rule->min ? *rule->min : usual;
    };
    // The widest clearance any two nets ask for: beyond it nothing needs measuring.
    double widest = std::max(static_cast<double>(board.widestClearance()), custom.widest("clearance"));
    for (const CopperItem& item : items) widest = std::max(widest, static_cast<double>(core::ownClearance(board, item).value_or(0)));

    // Copper a footprint draws itself - pads without a name and without a net: the bridge of a net tie, an aerial, a
    // land in pieces - belongs to the pads it touches: the nets of those pads may reach it.
    std::map<int, std::vector<int>> netsOfPiece;   // by the item
    {
        const auto isPiece = [&](const CopperItem& item) {
            return item.kind == CopperItem::Kind::Pad && item.net == 0 && board.footprints[item.index].pads[item.padIndex].name.empty();
        };
        std::map<int, std::vector<int>> ofPart;
        for (std::size_t i = 0; i < items.size(); ++i) if (items[i].kind == CopperItem::Kind::Pad) ofPart[items[i].index].push_back(static_cast<int>(i));
        for (const auto& [f, mine] : ofPart) {
            if (std::none_of(mine.begin(), mine.end(), [&](int i) { return isPiece(items[i]); })) continue;
            const core::Footprint& part = board.footprints[f];
            std::vector<char> seen(mine.size(), 0);
            for (std::size_t s = 0; s < mine.size(); ++s) {
                if (seen[s] || !isPiece(items[mine[s]])) continue;
                std::vector<std::size_t> conductor{s};
                std::vector<int> pads;
                seen[s] = 1;
                for (std::size_t k = 0; k < conductor.size(); ++k) {
                    const CopperItem& here = items[mine[conductor[k]]];
                    for (std::size_t o = 0; o < mine.size(); ++o) {
                        const CopperItem& there = items[mine[o]];
                        if (o == conductor[k] || !here.sharesLayer(there) || !boxesNear(here.shape, there.shape, 0) || core::distance(here.shape, there.shape) > kTolerance) continue;
                        if (!isPiece(there)) pads.push_back(mine[o]);
                        else if (!seen[o]) seen[o] = 1, conductor.push_back(o);
                    }
                }
                std::vector<int> nets;
                for (int pad : pads) if (items[pad].net > 0) nets.push_back(items[pad].net);
                for (std::size_t piece : conductor) netsOfPiece[mine[piece]] = nets;
                // Two nets joined by the copper of the part, and nothing says it is meant.
                const auto tied = [&](const std::string& a, const std::string& b) {
                    return std::any_of(part.netTies.begin(), part.netTies.end(), [&](const std::vector<std::string>& group) {
                        return std::count(group.begin(), group.end(), a) && std::count(group.begin(), group.end(), b);
                    });
                };
                std::set<std::pair<std::string, std::string>> said;
                for (std::size_t x = 0; x < pads.size(); ++x) {
                    for (std::size_t y = x + 1; y < pads.size(); ++y) {
                        const CopperItem &a = items[pads[x]], &b = items[pads[y]];
                        const std::string &one = part.pads[a.padIndex].name, &two = part.pads[b.padIndex].name;
                        if (a.net == b.net || a.net == 0 || b.net == 0 || tied(one, two) || !said.insert(std::minmax(one, two)).second) continue;
                        add("short", "the copper drawn in " + part.reference + " joins the pads " + one + " (" + board.nets[a.net].name + ") and " + two + " (" + board.nets[b.net].name +
                            "); when it is meant so, name them as a net tie of the footprint", centreOf(b.shape), a.layer, 0, 0);
                    }
                }
            }
        }
    }

    // Copper of different nets: too close, or touching. Two things are named once, where they are nearest.
    std::map<std::tuple<int, int, int, int, int, int>, std::size_t> named;
    std::vector<double> itemLow(items.size()), itemHigh(items.size()), itemLowY(items.size()), itemHighY(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        itemLow[i] = items[i].shape.min().x, itemHigh[i] = items[i].shape.max().x;
        itemLowY[i] = items[i].shape.min().y, itemHighY[i] = items[i].shape.max().y;
    }
    for (const auto& [i, j] : pairsNearInX(itemLow, itemHigh, widest, itemLowY, itemHighY, [&](std::size_t i, std::size_t j) {
             return (items[i].net != items[j].net || items[i].net == 0) && items[i].sharesLayer(items[j]);
         })) {
        {
            const CopperItem& a = items[i];
            const CopperItem& b = items[j];
            if (a.net == b.net && a.net != 0) {
                continue;
            }
            // Unconnected pads of one footprint are left alone: their spacing
            // belongs to the footprint, not to the layout.
            if (a.net == 0 && b.net == 0 && a.kind == CopperItem::Kind::Pad &&
                b.kind == CopperItem::Kind::Pad && a.index == b.index) {
                continue;
            }
            // A pad without a number and without a net that lies on another pad of its footprint is a
            // piece of that pad: the opening for paste on a thermal pad, a land split in parts.
            if (a.kind == CopperItem::Kind::Pad && b.kind == CopperItem::Kind::Pad && a.index == b.index) {
                const auto piece = [&](const CopperItem& item) {
                    return item.net == 0 && board.footprints[item.index].pads[item.padIndex].name.empty();
                };
                if (piece(a) || piece(b)) {
                    continue;
                }
            }
            // Copper of no net (letters, a logo, tracks and vias not given one yet) joins nothing it could short; only
            // two pads without a net are two pins that must stay apart.
            if (a.net == 0 && b.net == 0 && !(a.kind == CopperItem::Kind::Pad && b.kind == CopperItem::Kind::Pad)) {
                continue;
            }
            if (!a.sharesLayer(b) || !boxesNear(a.shape, b.shape, widest)) {
                continue;
            }
            if (!netsOfPiece.empty()) {
                const auto reaches = [&](std::size_t piece, const CopperItem& other) {
                    const auto found = netsOfPiece.find(static_cast<int>(piece));
                    return found != netsOfPiece.end() && std::find(found->second.begin(), found->second.end(), other.net) != found->second.end();
                };
                if (reaches(i, b) || reaches(j, a)) continue;
            }
            const double gap = core::distance(a.shape, b.shape);
            // Where the two are nearest decides which rules count: an area with its own has the say there.
            // A tighter area counts as well when it holds either of the two wholly, with the room of the usual
            // clearance around it: that is how the pour and the routers use it.
            const auto ruled = [&] {
                const int layer = a.layer >= 0 ? a.layer : b.layer;
                const core::Coord usual = board.clearanceBetween(a.net, b.net, layer);
                const core::Coord there = board.clearanceAt(a.net, b.net, between(a.shape, b.shape), layer);
                if (there > usual) return there;
                return std::min({there, board.clearanceAround(a.net, b.net, a.shape, layer), board.clearanceAround(a.net, b.net, b.shape, layer)});
            };
            double clearance = static_cast<double>(board.ruleAreas.empty() ? board.clearanceBetween(a.net, b.net, a.layer >= 0 ? a.layer : b.layer) : ruled());
            const core::RuleConstraint* cleared = nullptr;
            if (custom.has("clearance")) {
                const core::RuleItem ra = ruleItem(board, a), rb = ruleItem(board, b);
                const core::RuleConstraint* rule = custom.find(board, "clearance", ra, &rb, a.layer >= 0 ? a.layer : b.layer);
                if (rule && rule->min) clearance = *rule->min, cleared = rule;
            }
            if (const std::optional<core::Coord> own = core::ownClearance(board, a, b)) clearance = static_cast<double>(*own), cleared = nullptr;
            // A gap short of the rule by up to 0.005 mm is rounding of the file it
            // came from (coordinates kept to 0.0001 mm, arcs as chords), not a fault: KiCad allows the same.
            if (gap + kClearanceSlack >= clearance && gap > kTolerance) {
                continue;
            }
            if (gap + kTolerance >= clearance) {
                continue;
            }
            Violation violation;
            violation.type = gap <= kTolerance ? "short" : "clearance";
            violation.severity = core::Severity::Error;
            violation.at = between(a.shape, b.shape);
            violation.layer = a.layer >= 0 ? a.layer : b.layer;
            violation.actualMm = gap / 1e6;
            violation.requiredMm = clearance / 1e6;
            violation.message = core::describe(board, a) + " (" + board.nets[a.net].name + ") and " +
                                core::describe(board, b) + " (" + board.nets[b.net].name + ") are " +
                                (gap <= kTolerance ? "touching" : mm(gap) + " apart") + ", rule is " +
                                mm(clearance) + byRule(cleared);
            // The strokes of one pour, the chords of one arc: the pair is told once. Two pours are told wherever they meet.
            if (a.kind != CopperItem::Kind::Zone || b.kind != CopperItem::Kind::Zone) {
                const auto piece = [](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad ? item.padIndex : 0; };
                const auto [known, fresh] = named.emplace(std::tuple{static_cast<int>(a.kind), a.index, piece(a), static_cast<int>(b.kind), b.index, piece(b)}, report.violations.size());
                if (!fresh) {
                    if (gap / 1e6 < report.violations[known->second].actualMm) report.violations[known->second] = violation;
                    continue;
                }
            }
            report.violations.push_back(violation);
        }
    }

    // An outline or an opening whose lines cross, its own or those of another: nobody can tell what is to be cut.
    if (severityOf(board, "outline_crossing") != core::Severity::Ignore) {
        std::vector<const std::vector<Point>*> rings{&board.outline};
        for (const std::vector<Point>& cutout : board.cutouts) rings.push_back(&cutout);
        const auto side = [](Point a, Point b, Point c) {
            const double turn = static_cast<double>(b.x - a.x) * static_cast<double>(c.y - a.y) - static_cast<double>(b.y - a.y) * static_cast<double>(c.x - a.x);
            const double length = std::hypot(static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y));
            return length > 0 && std::abs(turn) / length > 1000 ? (turn > 0 ? 1 : -1) : 0;   // nearer than a micrometre: on it
        };
        struct Box { core::Coord left, right, low, high; };
        std::vector<Box> boxes;
        for (const auto* ring : rings) {
            Box box{INT64_MAX, INT64_MIN, INT64_MAX, INT64_MIN};
            for (Point p : *ring) box = {std::min(box.left, p.x), std::max(box.right, p.x), std::min(box.low, p.y), std::max(box.high, p.y)};
            boxes.push_back(box);
        }
        for (std::size_t r = 0; r < rings.size(); ++r) {
            for (std::size_t q = r; q < rings.size(); ++q) {
                if (boxes[r].left > boxes[q].right || boxes[q].left > boxes[r].right || boxes[r].low > boxes[q].high || boxes[q].low > boxes[r].high) continue;
                const std::vector<Point>&one = *rings[r], &two = *rings[q];
                bool crossed = false;
                for (std::size_t i = 0; i < one.size() && !crossed; ++i) {
                    const Point a = one[i], b = one[(i + 1) % one.size()];
                    for (std::size_t j = r == q ? i + 1 : 0; j < two.size() && !crossed; ++j) {
                        const Point c = two[j], d = two[(j + 1) % two.size()];
                        if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x) || std::max(a.y, b.y) < std::min(c.y, d.y) || std::max(c.y, d.y) < std::min(a.y, b.y)) continue;
                        if (side(a, b, c) * side(a, b, d) >= 0 || side(c, d, a) * side(c, d, b) >= 0) continue;
                        crossed = true;
                        add("outline_crossing", r == q ? std::string(r == 0 ? "the outline of the board crosses itself" : "an opening of the board crosses itself")
                                                       : std::string(r == 0 ? "an opening of the board crosses its outline" : "two openings of the board cross each other"), between(Shape::capsule(core::toVec(a), core::toVec(b), 0), Shape::capsule(core::toVec(c), core::toVec(d), 0)), -1, 0, 0);
                    }
                }
            }
        }
    }

    // Lines of an outline that is not closed: they are no edge of the board yet.
    const std::vector<Point> openEnds = core::openEdgeEnds(board);
    for (const Point end : openEnds) {
        double gap = 1e300;
        for (const Point other : openEnds) {
            if (!(other == end)) gap = std::min(gap, std::hypot(static_cast<double>(other.x - end.x), static_cast<double>(other.y - end.y)));
        }
        add("open_outline", "a line on Edge.Cuts ends without meeting another, the nearest open end is " + mm(gap < 1e299 ? gap : 0) + " away", end, -1, gap < 1e299 ? gap / 1e6 : 0, 0);
    }

    // Copper against the board edge.
    if (board.outline.size() >= 3) {
        const double edge = static_cast<double>(board.rules.edgeClearance);
        // Every edge, of the outline and of the openings, with its box: only those within the rule of an
        // item are measured (a panel has thousands of edges, most of them far from any one item).
        struct Side {
            Vec2 a, b, low, high;
        };
        std::vector<Side> sides;
        const auto addSides = [&](const std::vector<Point>& ring) {
            for (std::size_t e = 0; e < ring.size(); ++e) {
                const Vec2 a = core::toVec(ring[e]), b = core::toVec(ring[(e + 1) % ring.size()]);
                sides.push_back({a, b, {std::min(a.x, b.x), std::min(a.y, b.y)}, {std::max(a.x, b.x), std::max(a.y, b.y)}});
            }
        };
        addSides(board.outline);
        for (const std::vector<Point>& cutout : board.cutouts) addSides(cutout);
        std::vector<std::pair<Vec2, Vec2>> cutoutBoxes;
        for (const std::vector<Point>& cutout : board.cutouts) {
            Vec2 low{1e300, 1e300}, high{-1e300, -1e300};
            for (Point p : cutout) low = {std::min(low.x, static_cast<double>(p.x)), std::min(low.y, static_cast<double>(p.y))}, high = {std::max(high.x, static_cast<double>(p.x)), std::max(high.y, static_cast<double>(p.y))};
            cutoutBoxes.emplace_back(low, high);
        }
        const double reach = std::max(edge, custom.widest("edge_clearance")) + kTolerance;
        for (const CopperItem& item : items) {
            const Point centre = centreOf(item.shape);
            // A castellated pad is cut through by the edge.
            if (item.kind == CopperItem::Kind::Pad && board.footprints[static_cast<std::size_t>(item.index)].pads[static_cast<std::size_t>(item.padIndex)].use == core::PadUse::Castellated) continue;
            if (!core::insidePolygon(core::toVec(centre), board.outline)) {
                add("outside_board", core::describe(board, item) + " is outside the board outline", centre, item.layer, 0, 0);
                continue;
            }
            const Vec2 low = item.shape.min(), high = item.shape.max();
            double gap = 1e300;
            for (const Side& side : sides) {
                if (side.low.x - reach > high.x || low.x - reach > side.high.x || side.low.y - reach > high.y || low.y - reach > side.high.y) continue;
                gap = std::min(gap, core::distance(item.shape, Shape::capsule(side.a, side.b, 0)));
            }
            // The openings cut through the board are edges too.
            bool cutAway = false;
            const Vec2 c = core::toVec(centre);
            for (std::size_t k = 0; k < board.cutouts.size() && !cutAway; ++k) {
                const auto& [cl, ch] = cutoutBoxes[k];
                if (c.x < cl.x || c.x > ch.x || c.y < cl.y || c.y > ch.y) continue;
                cutAway = core::insidePolygon(c, board.cutouts[k]);
            }
            if (cutAway) {
                add("outside_board", core::describe(board, item) + " is where the board is cut out", centre, item.layer, 0, 0);
                continue;
            }
            // The fingers of an edge connector stand at the edge by design; only over it they must not be.
            const bool finger = item.kind == CopperItem::Kind::Pad && core::isEdgeConnector(board.footprints[static_cast<std::size_t>(item.index)]);
            const double asked = custom.has("edge_clearance") ? limited("edge_clearance", ruleItem(board, item), edge) : edge;
            if (gap + kTolerance < (finger ? 50'000 : asked)) {
                add("edge_clearance",
                    core::describe(board, item) + " is " + mm(gap) + " from the board edge, rule is " + mm(asked) + (custom.has("edge_clearance") ? byRule(limit) : ""),
                    centre, item.layer, gap / 1e6, asked / 1e6);
            }
        }
    }

    // Copper against holes without copper (mounting holes, the pegs of a connector), also that of the same part.
    const double usualHoleGap = static_cast<double>(board.rules.holeClearance);
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        for (const core::Pad& pad : board.footprints[f].pads) {
            if (pad.type != core::PadType::Mechanical || pad.drill <= 0) {
                continue;
            }
            const core::PadHole drilled = core::padHole(board.footprints[f], pad);
            const Shape hole = Shape::capsule(core::toVec(drilled.a), core::toVec(drilled.b), static_cast<double>(drilled.width) / 2);
            for (const CopperItem& item : items) {
                double holeGap = usualHoleGap;
                // A rule for this pair looks after it (MoreChecks), wider or tighter.
                if (custom.has("hole_clearance")) {
                    const core::RuleItem asking = core::padItem(board, board.footprints[f], pad), other = ruleItem(board, item);
                    if (const core::RuleConstraint* rule = custom.find(board, "hole_clearance", other, &asking, item.layer); rule && rule->min) continue;
                }
                if ((item.kind == CopperItem::Kind::Pad && item.index == static_cast<int>(f) && &board.footprints[f].pads[static_cast<std::size_t>(item.padIndex)] == &pad) || !boxesNear(item.shape, hole, holeGap)) {
                    continue;
                }
                const double gap = core::distance(item.shape, hole);
                if (gap + kClearanceSlack < holeGap) {
                    const bool own = item.kind == CopperItem::Kind::Pad && item.index == static_cast<int>(f);
                    add(own ? "hole_clearance_own" : "hole_clearance",
                        core::describe(board, item) + " is " + mm(gap) + (own ? " from a hole without copper of its own footprint" : " from a hole without copper") + ", rule is " + mm(holeGap),
                        centreOf(hole), item.layer, gap / 1e6, holeGap / 1e6);
                }
            }
        }
    }

    for (std::size_t t = 0; t < board.tracks.size(); ++t) {
        const core::Track& track = board.tracks[t];
        core::Coord narrowest = board.minTrackWidthAt({(track.a.x + track.b.x) / 2, (track.a.y + track.b.y) / 2}, track.layer);
        if (custom.has("track_width") && !track.teardrop) {
            const core::RuleItem item{core::RuleItem::Kind::Track, static_cast<int>(t), -1, track.net, track.layer, Shape::capsule(core::toVec(track.a), core::toVec(track.b), static_cast<double>(track.width) / 2)};
            const core::RuleConstraint* rule = custom.find(board, "track_width", item);
            if (rule && rule->min) narrowest = core::toCoord(*rule->min);
            if (rule && rule->max && static_cast<double>(track.width) > *rule->max + kTolerance) {
                add("track_width", "track " + std::to_string(t) + " is " + mm(static_cast<double>(track.width)) + " wide, the most is " + mm(*rule->max) + " (rule " + rule->rule + ")",
                    track.a, track.layer, core::toMm(track.width), *rule->max / 1e6);
            }
        }
        if (track.width < narrowest) {
            add("track_width",
                "track " + std::to_string(t) + " is " + mm(static_cast<double>(track.width)) +
                    " wide, minimum is " + mm(static_cast<double>(narrowest)),
                track.a, track.layer, core::toMm(track.width), core::toMm(narrowest));
        }
    }
    for (std::size_t v = 0; v < board.vias.size(); ++v) {
        const core::Via& via = board.vias[v];
        // A micro via is judged by the micro via of the rules, not by the smallest drill for the others.
        const core::Coord least = core::viaIsMicro(board, via) ? std::min(board.rules.minViaDrill, board.rules.microViaDrill) : board.rules.minViaDrill;
        const core::RuleItem asking{core::RuleItem::Kind::Via, static_cast<int>(v), -1, via.net, -1, Shape::circle(core::toVec(via.position), static_cast<double>(via.diameter) / 2)};
        if (const core::RuleConstraint* rule = custom.find(board, "hole_size", asking)) {
            const double is = static_cast<double>(via.drill);
            if ((rule->min && is + kTolerance < *rule->min) || (rule->max && is - kTolerance > *rule->max)) {
                const double wanted = rule->min && is < *rule->min ? *rule->min : *rule->max;
                add("via_drill", "via " + std::to_string(v) + " has a " + mm(is) + " drill, the rule " + rule->rule + " asks for " + mm(wanted), via.position, -1, is / 1e6, wanted / 1e6);
            }
        } else if (via.drill < least) {
            add("via_drill",
                "via " + std::to_string(v) + " has a " + mm(static_cast<double>(via.drill)) +
                    " drill, minimum is " + mm(static_cast<double>(least)),
                via.position, -1, core::toMm(via.drill), core::toMm(least));
        }
    }

    // What the manufacturer can drill and leave standing.
    const core::Rules& rules = board.rules;
    for (std::size_t v = 0; v < board.vias.size(); ++v) {
        const core::Via& via = board.vias[v];
        const bool micro = core::viaIsMicro(board, via);
        const core::Coord across = micro ? std::min(rules.minViaDiameter, rules.microViaDiameter) : rules.minViaDiameter;
        const core::Coord around = micro ? std::min(rules.minAnnularRing, (rules.microViaDiameter - rules.microViaDrill) / 2) : rules.minAnnularRing;
        const core::RuleItem asking{core::RuleItem::Kind::Via, static_cast<int>(v), -1, via.net, -1, Shape::circle(core::toVec(via.position), static_cast<double>(via.diameter) / 2)};
        if (const core::RuleConstraint* rule = custom.find(board, "via_diameter", asking)) {
            const double is = static_cast<double>(via.diameter);
            if ((rule->min && is + kTolerance < *rule->min) || (rule->max && is - kTolerance > *rule->max)) {
                const double wanted = rule->min && is < *rule->min ? *rule->min : *rule->max;
                add("via_diameter", "via " + std::to_string(v) + " is " + mm(is) + " across, the rule " + rule->rule + " asks for " + mm(wanted), via.position, -1, is / 1e6, wanted / 1e6);
            }
        } else if (via.diameter < across) {
            add("via_diameter", "via " + std::to_string(v) + " is " + mm(static_cast<double>(via.diameter)) + " across, minimum is " +
                mm(static_cast<double>(across)), via.position, -1, core::toMm(via.diameter), core::toMm(across));
        }
        // A blind or buried via only between the layers the maker drills, when the rules name them.
        if (!rules.viaSpans.empty() && !core::viaIsThrough(board, via)) {
            const int first = core::viaFirstLayer(board, via), last = core::viaLastLayer(board, via);
            const bool drilled = std::any_of(rules.viaSpans.begin(), rules.viaSpans.end(), [&](const std::pair<int, int>& span) {
                return std::min(span.first, span.second) == first && std::max(span.first, span.second) == last;
            });
            if (!drilled) {
                add("via_span", "via " + std::to_string(v) + " joins copper layers " + std::to_string(first + 1) + " to " + std::to_string(last + 1) +
                    ", which the rules do not list as drilled", via.position, first, 0, 0);
            }
        }
        if (via.backDrill > 0) {
            const std::string name = "the back drill of via " + std::to_string(v);
            const int from = via.backDrillFromBack ? via.backDrillTo : 0, to = via.backDrillFromBack ? board.copperLayers - 1 : via.backDrillTo;
            const auto [kept, keptTo] = core::viaCopperSpan(board, via);
            if (via.backDrill <= via.drill) add("back_drill", name + " is not wider than its hole", via.position, -1, core::toMm(via.backDrill), core::toMm(via.drill));
            if (kept == keptTo) add("back_drill", name + " leaves copper on one layer only", via.position, kept, 0, 0);
            const core::Shape bore = core::Shape::circle(core::toVec(via.position), static_cast<double>(via.backDrill) / 2);
            std::set<int> said;
            for (const core::CopperItem& item : core::collectCopper(board)) {
                if (item.kind == core::CopperItem::Kind::Via && item.index == static_cast<int>(v)) continue;
                for (int layer = from; layer <= to; ++layer) {
                    if (!item.onLayer(layer) || said.count(layer)) continue;
                    const double gap = core::distance(bore, item.shape);
                    if (gap + kTolerance >= static_cast<double>(rules.holeClearance)) continue;
                    said.insert(layer);
                    add("back_drill", name + " runs into copper of " + (item.net > 0 ? board.nets[static_cast<std::size_t>(item.net)].name : std::string("no net")) + " on " + board.layerName(layer),
                        via.position, layer, std::max(0.0, gap) / 1e6, core::toMm(rules.holeClearance));
                }
            }
        }
        core::Coord least = via.diameter;   // on its layers
        if (!via.sizes.empty()) {
            const auto [first, last] = core::viaCopperSpan(board, via);
            for (int layer = first; layer <= last; ++layer) if (const core::Coord there = core::viaDiameterOn(board, via, layer); there > 0) least = std::min(least, there);
        }
        const double ring = static_cast<double>(least - via.drill) / 2;
        const double ringLeast = limited("annular_width", asking, static_cast<double>(around));
        if (ring + kTolerance < ringLeast) {
            add("annular_ring", "via " + std::to_string(v) + " has a ring of " + mm(ring) + ", minimum is " +
                mm(ringLeast) + byRule(limit), via.position, -1, ring / 1e6, ringLeast / 1e6);
        }
    }
    for (const core::Footprint& footprint : board.footprints) {
        for (const core::Pad& pad : footprint.pads) {
            if (pad.drill <= 0) {
                continue;
            }
            const Point at = core::padPosition(footprint, pad);
            const std::string name = footprint.reference + "." + pad.name;
            const core::Coord bit = core::padDrillWidth(pad);   // a slot is milled with a bit as wide as the slot
            const core::RuleItem asking = custom.empty() ? core::RuleItem{} : core::padItem(board, footprint, pad);
            const core::RuleConstraint* sized = custom.empty() ? nullptr : custom.find(board, "hole_size", asking);
            const double smallest = sized && sized->min ? *sized->min : static_cast<double>(rules.minHole);
            if (static_cast<double>(bit) + 0.5 < smallest) {
                add("hole_size", "the hole of " + name + " is " + mm(static_cast<double>(bit)) + ", minimum is " +
                    mm(smallest) + byRule(sized), at, -1, core::toMm(bit), smallest / 1e6);
            }
            if (sized && sized->max && static_cast<double>(bit) > *sized->max + 0.5) {
                add("hole_size", "the hole of " + name + " is " + mm(static_cast<double>(bit)) + ", the most is " + mm(*sized->max) + byRule(sized), at, -1, core::toMm(bit), *sized->max / 1e6);
            }
            if (pad.type == core::PadType::ThroughHole) {
                // Across each side of the pad: a slot is measured against the pad side it runs along.
                const auto ringOf = [](const core::Pad& pad) {
                    const core::Coord holeX = pad.drill, holeY = core::padSlot(pad) ? pad.drillHeight : pad.drill;
                    double ring = static_cast<double>(std::min(pad.width - holeX, pad.height - holeY)) / 2;
                    if (pad.shape == core::PadShape::Polygon && pad.outline.size() >= 3 && !core::padSlot(pad)) {
                        // The hole need not be in the middle of such a pad: the nearest side counts.
                        double nearest = 1e300;
                        for (std::size_t i = 0; i < pad.outline.size(); ++i) {
                            nearest = std::min(nearest, core::pointSegmentDistance({0, 0}, core::toVec(pad.outline[i]), core::toVec(pad.outline[(i + 1) % pad.outline.size()])));
                        }
                        ring = (core::insidePolygon({0, 0}, pad.outline) ? nearest : 0) - static_cast<double>(pad.drill) / 2;
                    }
                    return ring;
                };
                // The least of all layers: some may have another shape of their own.
                double ring = ringOf(pad);
                for (int layer = 1; !pad.forms.empty() && layer < board.copperLayers; ++layer) {
                    const core::PadForm* form = core::padFormOn(board.copperLayers, footprint, pad, footprint.side == core::Side::Front ? layer : board.copperLayers - 1 - layer);
                    if (form && form->width > 0 && form->height > 0) ring = std::min(ring, ringOf(core::padOnLayer(board.copperLayers, footprint, pad, footprint.side == core::Side::Front ? layer : board.copperLayers - 1 - layer)));
                }
                const double least = custom.empty() ? static_cast<double>(rules.minAnnularRing) : limited("annular_width", asking, static_cast<double>(rules.minAnnularRing));
                if (ring + kTolerance < least) {
                    add("annular_ring", "pad " + name + " has a ring of " + mm(ring) + ", minimum is " +
                        mm(least) + (custom.empty() ? "" : byRule(limit)), at, -1, ring / 1e6, least / 1e6);
                }
            }
        }
    }
    // Holes of one footprint are left alone: their spacing belongs to the footprint.
    const std::vector<Hole> holes = drilledHoles(board);
    const double usualWall = static_cast<double>(rules.holeToHole), wall = usualWall;
    std::vector<double> holeLow(holes.size()), holeHigh(holes.size()), holeLowY(holes.size()), holeHighY(holes.size());
    for (std::size_t i = 0; i < holes.size(); ++i) {
        holeLow[i] = static_cast<double>(std::min(holes[i].at.x, holes[i].to.x)) - holes[i].radius;
        holeHigh[i] = static_cast<double>(std::max(holes[i].at.x, holes[i].to.x)) + holes[i].radius;
        holeLowY[i] = static_cast<double>(std::min(holes[i].at.y, holes[i].to.y)) - holes[i].radius;
        holeHighY[i] = static_cast<double>(std::max(holes[i].at.y, holes[i].to.y)) + holes[i].radius;
    }
    for (const auto& [i, j] : pairsNearInX(holeLow, holeHigh, std::max({0.0, wall, custom.widest("hole_to_hole")}) + kTolerance, holeLowY, holeHighY, [](std::size_t, std::size_t) { return true; })) {
        {
            const Hole& a = holes[i];
            const Hole& b = holes[j];
            if ((a.footprint >= 0 && a.footprint == b.footprint) || !a.meets(b)) {
                continue;  // and two holes in different depths of the board never meet
            }
            const double gap = (a.slot || b.slot ? core::segmentDistance(core::toVec(a.at), core::toVec(a.to), core::toVec(b.at), core::toVec(b.to))
                                                 : std::hypot(static_cast<double>(a.at.x - b.at.x), static_cast<double>(a.at.y - b.at.y))) -
                               a.radius - b.radius;
            double wall = usualWall;
            const core::RuleConstraint* walled = nullptr;
            if (custom.has("hole_to_hole")) {
                const auto item = [&](const Hole& hole, std::size_t index) {
                    const Shape shape = Shape::capsule(core::toVec(hole.at), core::toVec(hole.to), hole.radius);
                    return index < board.vias.size() ? core::RuleItem{core::RuleItem::Kind::Via, static_cast<int>(index), -1, board.vias[index].net, -1, shape}
                                                     : core::RuleItem{core::RuleItem::Kind::Hole, hole.footprint, -1, 0, -1, shape};
                };
                const core::RuleItem ra = item(a, i), rb = item(b, j);
                const core::RuleConstraint* rule = walled = custom.find(board, "hole_to_hole", ra, &rb);
                if (rule && rule->min) wall = *rule->min;
            }
            if (gap + kTolerance < wall) {
                add("hole_to_hole", a.name + " and " + b.name + " are " + (gap <= 0 ? std::string("drilled into each other") : mm(gap) + " apart") +
                    ", rule is " + mm(wall) + byRule(walled), {(a.at.x + b.at.x) / 2, (a.at.y + b.at.y) / 2}, -1, gap / 1e6, wall / 1e6);
            }
        }
    }

    // Differential pairs: both halves routed, and one much longer than the other.
    if (rules.diffPairSkew > 0) {
        for (const core::DiffPair& pair : core::findDiffPairs(board)) {
            const double plus = core::netLength(board, pair.positive), minus = core::netLength(board, pair.negative);
            if (plus <= 0 || minus <= 0) continue;
            const double skew = std::abs(plus - minus);
            if (skew > static_cast<double>(rules.diffPairSkew) + kTolerance) {
                Point at{};
                const int shorter = plus < minus ? pair.positive : pair.negative;
                for (const core::Track& track : board.tracks) {
                    if (track.net == shorter) {
                        at = {(track.a.x + track.b.x) / 2, (track.a.y + track.b.y) / 2};
                        break;
                    }
                }
                add("diff_pair_skew", "the pair " + pair.name + ": " + board.nets[pair.positive].name + " is " + mm(plus) + ", " + board.nets[pair.negative].name +
                    " is " + mm(minus) + "; they differ by " + mm(skew) + ", rule is " + mm(static_cast<double>(rules.diffPairSkew)),
                    at, -1, skew / 1e6, static_cast<double>(rules.diffPairSkew) / 1e6);
            }
        }
    }

    // Differential pairs: where the two run side by side, the gap between them is the one the rules ask for.
    if (rules.diffPairGap > 0) {
        for (const core::DiffPair& pair : core::findDiffPairs(board)) {
            if (const core::NetClass* netClass = board.classOf(pair.positive); netClass && netClass->diffImpedance > 0) continue;  // judged by its impedance below
            const core::DiffPairCoupling coupling = core::diffPairCoupling(board, pair, rules.diffPairGap);
            if (coupling.off <= 0) continue;
            add("diff_pair_gap", "the pair " + pair.name + ": along " + mm(coupling.off) + " of the " + mm(coupling.coupled) + " the two run side by side, the gap is not " +
                mm(static_cast<double>(rules.diffPairGap)) + "; the furthest off is " + mm(coupling.worst),
                coupling.at, -1, coupling.worst / 1e6, static_cast<double>(rules.diffPairGap) / 1e6);
        }
    }

    // Differential pairs: not side by side for longer than the rules allow.
    if (rules.diffPairUncoupled > 0) {
        for (const core::DiffPair& pair : core::findDiffPairs(board)) {
            if (core::netLength(board, pair.positive) <= 0 || core::netLength(board, pair.negative) <= 0) continue;
            // Beside means within three gaps; without a gap in the rules within 0.6 mm.
            const core::Coord reach = rules.diffPairGap > 0 ? 3 * rules.diffPairGap : core::fromMm(0.6);
            const core::DiffPairUncoupled apart = core::diffPairUncoupled(board, pair, reach);
            if (apart.length <= static_cast<double>(rules.diffPairUncoupled) + kTolerance) continue;
            add("diff_pair_uncoupled", "the pair " + pair.name + ": the tracks run apart for " + mm(apart.length) + ", rule is " +
                mm(static_cast<double>(rules.diffPairUncoupled)), apart.at, -1, apart.length / 1e6, static_cast<double>(rules.diffPairUncoupled) / 1e6);
        }
    }

    // Nets whose class asks for an impedance: their tracks against the build of the board, a tenth
    // either way allowed. One finding for a net and a layer, at the track furthest off.
    {
        std::map<std::pair<int, int>, std::tuple<double, std::size_t, double>> worst;  // (net, layer) -> how far off, track, its length together
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const core::Track& track = board.tracks[t];
            const double asked = core::impedanceOf(board, track.net);
            if (asked <= 0 || track.teardrop) continue;
            const double has = core::trackImpedance(board, track.layer, track.width, core::coplanarGapOf(board, track.net));
            if (has <= 0 || std::abs(has - asked) <= asked * 0.1) continue;
            auto& entry = worst.try_emplace({track.net, track.layer}, 0.0, t, 0.0).first->second;
            if (std::abs(has - asked) > std::get<0>(entry)) {
                std::get<0>(entry) = std::abs(has - asked);
                std::get<1>(entry) = t;
            }
            std::get<2>(entry) += core::trackLength(track);
        }
        for (const auto& [where, entry] : worst) {
            const core::Track& track = board.tracks[std::get<1>(entry)];
            const double asked = core::impedanceOf(board, track.net), has = core::trackImpedance(board, track.layer, track.width, core::coplanarGapOf(board, track.net));
            const core::Coord fits = core::widthForImpedance(board, track.layer, asked, core::coplanarGapOf(board, track.net));
            char ohms[96];
            std::snprintf(ohms, sizeof ohms, "%.1f ohm, its class asks for %.1f ohm", has, asked);
            add("impedance", board.nets[static_cast<std::size_t>(track.net)].name + " on " + board.layerName(track.layer) + ": " + mm(std::get<2>(entry)) +
                " of track " + mm(static_cast<double>(track.width)) + " wide has " + ohms +
                (fits > 0 ? "; " + mm(static_cast<double>(fits)) + " would fit" : "; no width gives it on this layer"),
                {(track.a.x + track.b.x) / 2, (track.a.y + track.b.y) / 2}, track.layer, core::toMm(track.width), core::toMm(fits));
        }
    }

    // Nets whose class asks for ground beside their tracks: every half millimetre along them, on both sides, a
    // pour of another net must stand just beyond the gap. Some of the way is always without it (at pads, vias
    // and bends), so a quarter of it is let go. One finding for a net and a layer.
    {
        std::map<int, std::vector<const core::Zone*>> poured;   // by layer
        const auto coveredAt = [&](core::Vec2 at, int layer, int net) {
            if (poured.empty()) {
                for (const core::Zone& zone : board.zones) poured[zone.layer].push_back(&zone);
            }
            for (const core::Zone* zone : poured[layer]) {
                if (zone->net == net) continue;
                if (!zone->filled.empty()) {
                    bool inside = false;
                    for (const std::vector<core::Point>& ring : zone->filled) inside = inside != core::insidePolygon(at, ring);
                    if (inside) return true;
                    continue;
                }
                const double reach = static_cast<double>(zone->minWidth) / 2;
                for (const auto& [a, b] : zone->fill) {
                    if (core::distance(at, core::Shape::capsule(core::toVec(a), core::toVec(b), reach)) <= 0) return true;
                }
            }
            return false;
        };
        // The inner side of a track of a differential pair looks at its partner, not at ground: one side is enough there.
        std::set<int> paired;
        for (const core::DiffPair& pair : core::findDiffPairs(board)) paired.insert(pair.positive), paired.insert(pair.negative);
        struct Bare {
            double all = 0, without = 0;
            core::Point at;
        };
        std::map<std::pair<int, int>, Bare> bare;
        for (const core::Track& track : board.tracks) {
            const core::Coord gap = core::coplanarGapOf(board, track.net);
            if (gap <= 0 || track.teardrop || (track.layer != 0 && track.layer != board.copperLayers - 1)) continue;
            const std::vector<core::Point> way = core::trackPoints(track);
            const double off = static_cast<double>(track.width) / 2 + static_cast<double>(gap) + 50'000;
            Bare& entry = bare[{track.net, track.layer}];
            for (std::size_t k = 1; k < way.size(); ++k) {
                const core::Vec2 a = core::toVec(way[k - 1]), b = core::toVec(way[k]);
                const double length = std::hypot(b.x - a.x, b.y - a.y);
                if (length <= 0) continue;
                const int places = std::max(1, static_cast<int>(length / 500'000));
                const double ux = (b.x - a.x) / length, uy = (b.y - a.y) / length;
                for (int i = 0; i < places; ++i) {
                    const double along = length * (i + 0.5) / places;
                    const core::Vec2 middle{a.x + ux * along, a.y + uy * along};
                    entry.all += length / places;
                    const int sides = (coveredAt({middle.x - uy * off, middle.y + ux * off}, track.layer, track.net) ? 1 : 0) +
                                      (coveredAt({middle.x + uy * off, middle.y - ux * off}, track.layer, track.net) ? 1 : 0);
                    if (sides >= (paired.count(track.net) ? 1 : 2)) continue;
                    if (entry.without <= 0) entry.at = {static_cast<core::Coord>(middle.x), static_cast<core::Coord>(middle.y)};
                    entry.without += length / places;
                }
            }
        }
        for (const auto& [where, entry] : bare) {
            if (entry.without <= entry.all / 4 || entry.without < 1e6) continue;
            const core::Coord gap = core::coplanarGapOf(board, where.first);
            add("coplanar", board.nets[static_cast<std::size_t>(where.first)].name + " on " + board.layerName(where.second) + ": along " + mm(entry.without) + " of " + mm(entry.all) +
                " no ground is poured on both sides at the coplanar gap of " + mm(static_cast<double>(gap)), entry.at, where.second,
                core::toMm(static_cast<core::Coord>(entry.without)), 0);
        }
    }

    // Pairs whose class asks for a differential impedance: on every layer the two run side by side, the gap
    // that gives it for the width they are drawn with there. Judged as the pair gap of the rules is.
    for (const core::DiffPair& pair : core::findDiffPairs(board)) {
        const core::NetClass* netClass = board.classOf(pair.positive);
        if (!netClass || netClass->diffImpedance <= 0) continue;
        for (int layer = 0; layer < board.copperLayers; ++layer) {
            // The tracks of the pair on this layer alone, and the width most of the positive ones have.
            core::Board only;
            only.nets = board.nets;
            only.copperLayers = board.copperLayers;
            std::map<core::Coord, double> widths;
            for (const core::Track& track : board.tracks) {
                if (track.layer != layer || track.teardrop || (track.net != pair.positive && track.net != pair.negative)) continue;
                only.tracks.push_back(track);
                if (track.net == pair.positive) widths[track.width] += core::trackLength(track);
            }
            if (widths.empty()) continue;
            const core::Coord width = std::max_element(widths.begin(), widths.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
            const core::Coord gap = core::pairGapForImpedance(board, layer, width, netClass->diffImpedance, netClass->coplanarGap);
            char ohms[48];
            std::snprintf(ohms, sizeof ohms, "%.1f ohm", netClass->diffImpedance);
            if (gap <= 0) {
                if (core::trackSurround(board, layer).height <= 0) continue;   // a board of one layer: nothing to tell
                const core::Track& first = only.tracks.front();
                add("diff_pair_gap", "the pair " + pair.name + " on " + board.layerName(layer) + ": no gap gives tracks " + mm(static_cast<double>(width)) +
                    " wide the " + ohms + " its class asks for", {(first.a.x + first.b.x) / 2, (first.a.y + first.b.y) / 2}, layer, 0, 0);
                continue;
            }
            const core::DiffPairCoupling coupling = core::diffPairCoupling(only, pair, gap);
            if (coupling.off <= 0) continue;
            add("diff_pair_gap", "the pair " + pair.name + " on " + board.layerName(layer) + ": along " + mm(coupling.off) + " of the " + mm(coupling.coupled) +
                " the two run side by side, the gap is not the " + mm(static_cast<double>(gap)) + " that gives " + ohms + "; the furthest off is " + mm(coupling.worst),
                coupling.at, layer, coupling.worst / 1e6, static_cast<double>(gap) / 1e6);
        }
    }

    // Length groups: every routed net of a group as long as the group asks, within its tolerance.
    for (const core::Board::LengthGroup& group : board.lengthGroups) {
        const core::LengthGroupState state = core::lengthGroupState(board, group);
        for (const core::LengthGroupState::Net& net : state.nets) {
            if (net.fits) continue;
            Point at{};
            for (const core::Track& track : board.tracks) {
                if (track.net == net.net) {
                    at = {(track.a.x + track.b.x) / 2, (track.a.y + track.b.y) / 2};
                    break;
                }
            }
            if (group.byDelay) {
                const auto ps = [](double value) {
                    char buffer[32];
                    std::snprintf(buffer, sizeof buffer, "%.1f ps", value);
                    return std::string(buffer);
                };
                const double late = std::abs(net.delay - state.reference);
                add("length_group", "the group " + group.name + ": " + board.nets[static_cast<std::size_t>(net.net)].name + " takes " + ps(net.delay) + ", the group asks for " +
                    ps(state.reference) + (group.delayTarget > 0 ? "" : " (its slowest net)") + "; it is " + ps(late) + " off, the group allows " + ps(group.delayTolerance),
                    at, -1, late, group.delayTolerance);
                continue;
            }
            const double off = std::abs(net.length - state.reference);
            add("length_group", "the group " + group.name + ": " + board.nets[static_cast<std::size_t>(net.net)].name + " is " + mm(net.length) + ", the group asks for " +
                mm(state.reference) + (group.target > 0 ? "" : " (its longest net)") + "; it is " + mm(off) + " off, the group allows " + mm(static_cast<double>(group.tolerance)),
                at, -1, off / 1e6, static_cast<double>(group.tolerance) / 1e6);
        }
    }

    // Parts in each other's room.
    const std::vector<Courtyard> yards = courtyards(board);
    for (const Courtyard& yard : yards) {
        const core::Footprint& part = board.footprints[static_cast<std::size_t>(yard.footprint)];
        if (yard.open) add("courtyard_open", "the courtyard of " + part.reference + " (" + part.name + ") is not a closed line; the box round it is taken", part.position, yard.back ? board.copperLayers - 1 : 0, 0, 0);
    }
    const double usualRoom = static_cast<double>(rules.courtyardClearance);
    for (std::size_t i = 0; i < yards.size(); ++i) {
        for (std::size_t j = i + 1; j < yards.size(); ++j) {
            if (yards[i].back != yards[j].back || yards[i].footprint == yards[j].footprint) {
                continue;
            }
            const double gap = yardGap(yards[i], yards[j]);
            double room = usualRoom;
            const core::RuleConstraint* roomed = nullptr;
            if (custom.has("courtyard_clearance")) {
                const auto item = [&](const Courtyard& yard) {
                    const core::Footprint& part = board.footprints[static_cast<std::size_t>(yard.footprint)];
                    return core::RuleItem{core::RuleItem::Kind::Footprint, yard.footprint, -1, 0, yard.back ? board.copperLayers - 1 : 0, Shape::circle(core::toVec(part.position), 0)};
                };
                const core::RuleItem a = item(yards[i]), b = item(yards[j]);
                const core::RuleConstraint* rule = roomed = custom.find(board, "courtyard_clearance", a, &b);
                if (rule && rule->min) room = *rule->min;
            }
            // Courtyards that only touch are fine when no room is asked for.
            if (gap + kTolerance < room || (room == 0 && gap < -kTolerance)) {
                const core::Footprint& a = board.footprints[yards[i].footprint];
                const core::Footprint& b = board.footprints[yards[j].footprint];
                add("courtyard_overlap", a.reference + " and " + b.reference + (gap < 0 ? " stand in each other's room" : " are " + mm(gap) + " apart, rule is " + mm(room)) + byRule(roomed),
                    {(a.position.x + b.position.x) / 2, (a.position.y + b.position.y) / 2}, yards[i].back ? board.copperLayers - 1 : 0,
                    gap / 1e6, room / 1e6);
            }
        }
    }

    // The pins of one part come out where another stands: under it, or on the other side of the board.
    const bool plated = severityOf(board, "hole_in_courtyard") != core::Severity::Ignore, bare = severityOf(board, "bare_hole_in_courtyard") != core::Severity::Ignore;
    if (plated || bare) {
        std::vector<std::vector<Vec2>> rings;
        for (const Courtyard& yard : yards) rings.push_back(yard.outline.empty() ? std::vector<Vec2>(yard.corners, yard.corners + 4) : yard.outline);
        for (std::size_t f = 0; f < board.footprints.size(); ++f) {
            for (const core::Pad& pad : board.footprints[f].pads) {
                const bool copper = pad.type == core::PadType::ThroughHole;
                if (pad.drill <= 0 || pad.use == core::PadUse::Heat || !(copper ? plated : bare)) continue;
                const core::PadHole hole = core::padHole(board.footprints[f], pad);
                const Shape shape = Shape::capsule(core::toVec(hole.a), core::toVec(hole.b), static_cast<double>(hole.width) / 2);
                for (std::size_t y = 0; y < yards.size(); ++y) {
                    if (yards[y].footprint == static_cast<int>(f) || !boxesNear(shape, Shape::polygon(rings[y]), 0) || core::distance(shape, Shape::polygon(rings[y])) > 0) continue;
                    add(copper ? "hole_in_courtyard" : "bare_hole_in_courtyard", "the hole of " + board.footprints[f].reference + "." + pad.name + " stands in the room of " + board.footprints[yards[y].footprint].reference,
                        core::padPosition(board.footprints[f], pad), yards[y].back ? board.copperLayers - 1 : 0, 0, 0);
                }
            }
        }
    }

    // Silkscreen of one part over the pads of another: it would be printed on solder.
    const double usualSilkGap = static_cast<double>(rules.silkClearance);
    for (const core::PlacedGraphic& placed : core::placedGraphics(board)) {
        const core::FootprintGraphic& graphic = *placed.graphic;
        // The texts of the footprints (references, values) are a finding of their own, not reported
        // unless the rules ask for it: a factory clips them at the pads.
        const bool ownText = graphic.kind == core::FootprintGraphic::Kind::Text && placed.footprint >= 0;
        if (graphic.layer != core::DrawLayer::Silkscreen || placed.points.empty() ||
            (ownText && severityOf(board, "silk_text_over_pad") == core::Severity::Ignore)) {
            continue;
        }
        std::vector<Shape> strokes;
        double half = static_cast<double>(graphic.width) / 2;
        if (graphic.kind == core::FootprintGraphic::Kind::Text) {
            // A text drawn on the board itself: the strokes of its letters.
            half = static_cast<double>(core::textPenWidth(graphic)) / 2;
            for (const auto& [from, to] : core::placedTextStrokes(placed)) {
                strokes.push_back(Shape::capsule(core::toVec(from), core::toVec(to), half));
            }
        } else if (graphic.kind == core::FootprintGraphic::Kind::Circle) {
            strokes.push_back(Shape::circle(core::toVec(placed.points[0]), static_cast<double>(graphic.radius) + half));
        } else {
            const std::size_t count = placed.points.size();
            for (std::size_t k = 0; k + 1 < count || (graphic.kind == core::FootprintGraphic::Kind::Polygon && k < count); ++k) {
                strokes.push_back(Shape::capsule(core::toVec(placed.points[k]), core::toVec(placed.points[(k + 1) % count]), half));
            }
        }
        bool found = false;
        for (std::size_t f = 0; f < board.footprints.size() && !found; ++f) {
            if (static_cast<int>(f) == placed.footprint && !ownText) {
                continue;  // the drawing of a footprint over its own pads belongs to the footprint; its texts are moved on the board
            }
            const core::Footprint& other = board.footprints[f];
            for (const core::Pad& pad : other.pads) {
                const bool sameSide = pad.type == core::PadType::ThroughHole || (other.side == core::Side::Back) == placed.back;
                if (pad.type == core::PadType::Mechanical || !sameSide) {
                    continue;
                }
                const Shape copper = core::padShape(other, pad);
                double silkGap = usualSilkGap;
                const core::RuleConstraint* inked = nullptr;
                if (custom.has("silk_clearance")) {
                    const core::RuleItem ink{ownText || graphic.kind == core::FootprintGraphic::Kind::Text ? core::RuleItem::Kind::Text : core::RuleItem::Kind::Graphic, placed.footprint, -1, 0, -1, copper, &graphic, placed.text};
                    const core::RuleItem land = core::padItem(board, other, pad);
                    const core::RuleConstraint* rule = inked = custom.find(board, "silk_clearance", ink, &land);
                    if (rule && rule->min) silkGap = *rule->min;
                }
                for (const Shape& stroke : strokes) {
                    // A circle is drawn as a ring: a pad wholly inside it is not under the ink.
                    double gap = core::distance(stroke, copper);
                    if (graphic.kind == core::FootprintGraphic::Kind::Circle && !graphic.filled) {
                        const Vec2 centre = core::toVec(placed.points[0]);
                        const Point padAt = core::padPosition(other, pad);
                        const double away = std::hypot(static_cast<double>(padAt.x) - centre.x, static_cast<double>(padAt.y) - centre.y);
                        const double reach = static_cast<double>(std::max(pad.width, pad.height)) / 2;
                        if (away + reach < static_cast<double>(graphic.radius) - half - silkGap) {
                            gap = silkGap + 1e6;
                        }
                    }
                    if (gap + kTolerance < silkGap) {
                        if (ownText) {
                            add("silk_text_over_pad", "the text " + placed.text + " of " + board.footprints[placed.footprint].reference + " is " +
                                (gap <= 0 ? std::string("over") : mm(gap) + " from") + " pad " + other.reference + "." + pad.name + ", rule is " + mm(silkGap) + byRule(inked),
                                core::padPosition(other, pad), placed.back ? board.copperLayers - 1 : 0, gap / 1e6, silkGap / 1e6);
                            found = true;
                            break;
                        }
                        add("silk_over_pad", (placed.footprint < 0 ? std::string(graphic.kind == core::FootprintGraphic::Kind::Text ? "a text" : "a drawing") + " of the board on the silkscreen"
                                                                   : "the silkscreen of " + board.footprints[placed.footprint].reference) + " is " +
                            (gap <= 0 ? std::string("over") : mm(gap) + " from") + " pad " + other.reference + "." + pad.name + ", rule is " + mm(silkGap) + byRule(inked),
                            core::padPosition(other, pad), placed.back ? board.copperLayers - 1 : 0, gap / 1e6, silkGap / 1e6);
                        found = true;
                        break;
                    }
                }
                if (found) {
                    break;
                }
            }
        }
    }

    // Texts on the silkscreen printed over each other: the reference of one part across that of its
    // neighbour, or across a text of the board; and texts across the lines and shapes of the silkscreen.
    // Not reported unless the rules ask for it.
    const bool overTexts = severityOf(board, "silk_text_overlap") != core::Severity::Ignore, overDrawings = severityOf(board, "silk_text_over_drawing") != core::Severity::Ignore;
    if (overTexts || overDrawings) {
        struct Lettering {
            const core::PlacedGraphic* placed;
            std::vector<Shape> strokes;
            Vec2 low, high;
        };
        const std::vector<core::PlacedGraphic> all = core::placedGraphics(board);
        std::vector<Lettering> texts;
        for (const core::PlacedGraphic& placed : all) {
            const core::FootprintGraphic& graphic = *placed.graphic;
            if (graphic.kind != core::FootprintGraphic::Kind::Text || graphic.layer != core::DrawLayer::Silkscreen || placed.points.empty() || placed.text.empty()) continue;
            Lettering text{&placed, {}, {}, {}};
            const double half = static_cast<double>(core::textPenWidth(graphic)) / 2;
            for (const auto& [from, to] : core::placedTextStrokes(placed)) {
                const Shape stroke = Shape::capsule(core::toVec(from), core::toVec(to), half);
                const Vec2 a = stroke.min(), b = stroke.max();
                text.low = text.strokes.empty() ? a : Vec2{std::min(text.low.x, a.x), std::min(text.low.y, a.y)};
                text.high = text.strokes.empty() ? b : Vec2{std::max(text.high.x, b.x), std::max(text.high.y, b.y)};
                text.strokes.push_back(stroke);
            }
            if (!text.strokes.empty()) texts.push_back(std::move(text));
        }
        const auto named = [&](const Lettering& text) {
            return "the text " + text.placed->text + (text.placed->footprint >= 0 ? " of " + board.footprints[static_cast<std::size_t>(text.placed->footprint)].reference : std::string(" of the board"));
        };
        for (const core::PlacedGraphic& placed : all) {
            const core::FootprintGraphic& graphic = *placed.graphic;
            if (!overDrawings || graphic.kind == core::FootprintGraphic::Kind::Text || graphic.layer != core::DrawLayer::Silkscreen || placed.points.empty()) continue;
            const double half = static_cast<double>(graphic.width) / 2;
            std::vector<Shape> strokes;
            const auto closed = graphic.kind == core::FootprintGraphic::Kind::Polygon;
            if (graphic.kind == core::FootprintGraphic::Kind::Circle) {
                const Vec2 centre = core::toVec(placed.points[0]);
                const double radius = static_cast<double>(graphic.radius);
                if (graphic.filled) {
                    strokes.push_back(Shape::circle(centre, radius + half));
                } else {
                    const int sides = 48;   // the ring as short lines: within a quarter of a percent of the radius
                    for (int k = 0; k < sides; ++k) {
                        const double from = 2 * 3.14159265358979323846 * k / sides, to = 2 * 3.14159265358979323846 * (k + 1) / sides;
                        strokes.push_back(Shape::capsule({centre.x + radius * std::cos(from), centre.y + radius * std::sin(from)}, {centre.x + radius * std::cos(to), centre.y + radius * std::sin(to)}, half));
                    }
                }
            } else {
                const std::size_t count = placed.points.size();
                for (std::size_t k = 0; k + 1 < count || (closed && k < count); ++k) {
                    strokes.push_back(Shape::capsule(core::toVec(placed.points[k]), core::toVec(placed.points[(k + 1) % count]), half));
                }
            }
            if (strokes.empty()) continue;
            Vec2 low = strokes[0].min(), high = strokes[0].max();
            for (const Shape& stroke : strokes) {
                const Vec2 a = stroke.min(), b = stroke.max();
                low = {std::min(low.x, a.x), std::min(low.y, a.y)};
                high = {std::max(high.x, b.x), std::max(high.y, b.y)};
            }
            for (const Lettering& text : texts) {
                if (text.placed->back != placed.back || text.low.x > high.x || low.x > text.high.x || text.low.y > high.y || low.y > text.high.y) continue;
                const Shape* hit = nullptr;
                for (const Shape& letter : text.strokes) {
                    for (const Shape& stroke : strokes) {
                        if (core::distance(letter, stroke) <= 0) hit = &letter;
                    }
                    if (!hit && closed && graphic.filled && core::insidePolygon(letter.a, placed.points)) hit = &letter;
                    if (hit) break;
                }
                if (!hit) continue;
                add("silk_text_over_drawing", named(text) + " is printed over " + (placed.footprint >= 0 ? "the silkscreen of " + board.footprints[static_cast<std::size_t>(placed.footprint)].reference : std::string("a drawing of the board")),
                    {static_cast<core::Coord>(std::llround((hit->a.x + hit->b.x) / 2)), static_cast<core::Coord>(std::llround((hit->a.y + hit->b.y) / 2))}, placed.back ? board.copperLayers - 1 : 0, 0, 0);
            }
        }
        for (std::size_t i = 0; overTexts && i < texts.size(); ++i) {
            for (std::size_t j = i + 1; j < texts.size(); ++j) {
                const Lettering& a = texts[i];
                const Lettering& b = texts[j];
                // The texts of one footprint are laid out with it; the two sides of the board are printed apart.
                if (a.placed->back != b.placed->back || (a.placed->footprint >= 0 && a.placed->footprint == b.placed->footprint)) continue;
                if (a.low.x > b.high.x || b.low.x > a.high.x || a.low.y > b.high.y || b.low.y > a.high.y) continue;
                bool touch = false;
                for (std::size_t m = 0; m < a.strokes.size() && !touch; ++m) {
                    for (std::size_t n = 0; n < b.strokes.size() && !touch; ++n) {
                        const double gap = core::distance(a.strokes[m], b.strokes[n]);   // the ink of one letter on or too near the ink of another
                        touch = gap <= 0 || gap + kTolerance < static_cast<double>(rules.silkClearance);
                    }
                }
                if (touch) {
                    const Point at{static_cast<core::Coord>(std::llround((std::max(a.low.x, b.low.x) + std::min(a.high.x, b.high.x)) / 2)),
                                   static_cast<core::Coord>(std::llround((std::max(a.low.y, b.low.y) + std::min(a.high.y, b.high.y)) / 2))};
                    add("silk_text_overlap", named(a) + " is printed over " + named(b), at, a.placed->back ? board.copperLayers - 1 : 0, 0, 0);
                }
            }
        }
    }

    // Track ends that touch no other copper of their net.
    for (std::size_t t = 0; t < board.tracks.size(); ++t) {
        const core::Track& track = board.tracks[t];
        if (track.drawing) {
            continue;  // letters, a mark: not a connection that should lead somewhere
        }
        for (Point end : {track.a, track.b}) {
            const Shape tip = Shape::circle(core::toVec(end), 0);
            // Poured copper of the net holds an end as well: a stub that brings a pad to the pour.
            const bool held = std::any_of(items.begin(), items.end(), [&](const CopperItem& item) {
                return item.net == track.net && item.onLayer(track.layer) && !(item.kind == CopperItem::Kind::Track && item.index == static_cast<int>(t)) &&
                       core::distance(tip, item.shape) <= kTolerance;
            });
            if (!held) {
                add("dangling_track", "track " + std::to_string(t) + (track.net > 0 ? " of " + board.nets[track.net].name : " without a net") + " ends on nothing", end, track.layer, 0, 0);
            }
        }
    }

    // Areas kept free of copper: no track and no via may be in them.
    for (std::size_t k = 0; k < board.keepouts.size(); ++k) {
        const core::Keepout& keepout = board.keepouts[k];
        if (keepout.outline.size() < 3) {
            continue;
        }
        const auto touches = [&](const Shape& shape, core::Point at) {
            if (core::insidePolygon(core::toVec(at), keepout.outline)) {
                return true;
            }
            for (std::size_t e = 0; e < keepout.outline.size(); ++e) {
                const Shape side = Shape::capsule(core::toVec(keepout.outline[e]), core::toVec(keepout.outline[(e + 1) % keepout.outline.size()]), 0);
                if (core::distance(shape, side) <= 0) {
                    return true;
                }
            }
            return false;
        };
        // Parts: the room of a part (its courtyard, or the box around its pads) may not reach into the area.
        if (keepout.parts) {
            // A part with no courtyard drawn takes the box around its pads.
            std::vector<Courtyard> rooms = yards;
            for (std::size_t f = 0; f < board.footprints.size(); ++f) {
                const core::Footprint& part = board.footprints[f];
                const bool drawn = std::any_of(yards.begin(), yards.end(), [&](const Courtyard& yard) { return yard.footprint == static_cast<int>(f); });
                if (drawn || part.pads.empty()) continue;
                Vec2 low{1e300, 1e300}, high{-1e300, -1e300};
                for (const core::Pad& pad : part.pads) {
                    const Shape copper = core::padShape(part, pad);
                    low = {std::min(low.x, copper.min().x), std::min(low.y, copper.min().y)};
                    high = {std::max(high.x, copper.max().x), std::max(high.y, copper.max().y)};
                }
                Courtyard box;
                box.footprint = static_cast<int>(f);
                box.back = part.side == core::Side::Back;
                box.corners[0] = low;
                box.corners[1] = {high.x, low.y};
                box.corners[2] = high;
                box.corners[3] = {low.x, high.y};
                rooms.push_back(box);
            }
            for (const Courtyard& yard : rooms) {
                const bool sideFits = keepout.layer < 0 || (keepout.layer == 0 && !yard.back) || (keepout.layer == board.copperLayers - 1 && yard.back);
                if (!sideFits) continue;
                std::vector<Vec2> room = yard.outline;
                if (room.empty()) room.assign(yard.corners, yard.corners + 4);
                bool in = false;
                for (std::size_t c = 0; c < room.size() && !in; ++c) {
                    in = touches(Shape::capsule(room[c], room[(c + 1) % room.size()], 0), {static_cast<core::Coord>(room[c].x), static_cast<core::Coord>(room[c].y)});
                }
                // The whole area inside the room of a large part.
                if (!in) {
                    std::vector<core::Point> ring;
                    for (const Vec2& corner : room) ring.push_back({static_cast<core::Coord>(corner.x), static_cast<core::Coord>(corner.y)});
                    in = core::insidePolygon(core::toVec(keepout.outline[0]), ring);
                }
                if (in) {
                    const core::Footprint& part = board.footprints[yard.footprint];
                    add("keepout_part", part.reference + " stands in an area where parts are not allowed", part.position, yard.back ? board.copperLayers - 1 : 0, 0, 0);
                }
            }
        }
        if (!keepout.copper) {
            continue;
        }
        for (std::size_t t = 0; keepout.tracks && t < board.tracks.size(); ++t) {
            const core::Track& track = board.tracks[t];
            if (keepout.layer >= 0 && keepout.layer != track.layer) {
                continue;
            }
            const std::vector<Point> way = core::trackPoints(track);
            for (std::size_t i = 1; i < way.size(); ++i) {
                const Shape shape = Shape::capsule(core::toVec(way[i - 1]), core::toVec(way[i]), static_cast<double>(track.width) / 2);
                if (touches(shape, way[i - 1]) || touches(shape, way[i])) {
                    add("keepout", "track " + std::to_string(t) + " of " + board.nets[track.net].name + " is in a keepout area", core::trackMiddle(track), track.layer, 0, 0);
                    break;
                }
            }
        }
        for (std::size_t v = 0; keepout.vias && v < board.vias.size(); ++v) {
            const core::Via& via = board.vias[v];
            if (keepout.layer >= 0 && !core::viaOnLayer(board, via, keepout.layer)) continue;   // a blind or buried via under or over it
            if (touches(Shape::circle(core::toVec(via.position), static_cast<double>(via.diameter) / 2), via.position)) {
                add("keepout", "via " + std::to_string(v) + " of " + board.nets[via.net].name + " is in a keepout area", via.position, -1, 0, 0);
            }
        }
    }


    for (const core::Airwire& wire : core::findAirwires(board)) {
        const core::Footprint& from = board.footprints[wire.fromFootprint];
        const core::Footprint& to = board.footprints[wire.toFootprint];
        add("unconnected",
            "net " + board.nets[wire.net].name + ": " + from.reference + "." + from.pads[wire.fromPad].name +
                " is not connected to " + to.reference + "." + to.pads[wire.toPad].name,
            wire.from, -1, 0, 0);
        ++report.unconnected;
    }

    moreChecks(board, items, custom, add);

    // The solder mask: a strip between two openings thinner than the maker can leave falls away, and solder may run
    // from one pad to the next; and copper of another net in an opening, or too near it, is joined by the solder as well.
    if (severityOf(board, "mask_bridge") != core::Severity::Ignore) {
        constexpr double kClosed = -1e300;
        const auto partOf = [&](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad ? &board.footprints[item.index] : nullptr; };
        const auto padOf = [&](const CopperItem& item) -> const core::Pad& { return board.footprints[item.index].pads[item.padIndex]; };
        // How far the opening reaches over the copper of the item on every side; kClosed: it is under the mask.
        const auto opening = [&](const CopperItem& item) {
            if (item.kind == CopperItem::Kind::Pad) {
                const core::Pad& pad = padOf(item);
                const double grow = static_cast<double>(board.maskExpansionOf(board.footprints[item.index], pad));
                return grow <= -static_cast<double>(std::min(pad.width, pad.height)) / 2 ? kClosed : grow;
            }
            return item.kind == CopperItem::Kind::Via && !rules.viasCovered ? static_cast<double>(rules.maskExpansion) : kClosed;
        };
        std::vector<double> open(items.size());
        double widestOpening = 0;
        for (std::size_t i = 0; i < items.size(); ++i) open[i] = opening(items[i]), widestOpening = std::max(widestOpening, open[i]);
        const double slivers = custom.has("solder_mask_sliver") ? custom.widest("solder_mask_sliver") : 0;
        const double reach = 2 * widestOpening + std::max({static_cast<double>(rules.maskBridge), static_cast<double>(rules.maskToCopper), slivers}) + 1;
        const auto tied = [](const core::Footprint& part, const std::string& a, const std::string& b) {
            return a == b || std::any_of(part.netTies.begin(), part.netTies.end(), [&](const std::vector<std::string>& group) {
                return std::count(group.begin(), group.end(), a) && std::count(group.begin(), group.end(), b);
            });
        };
        // Copper that touches a pad of a net tie by the net of its fellow is where it belongs.
        const auto tiedByNet = [&](const CopperItem& pad, int net) {
            const core::Footprint* part = partOf(pad);
            if (!part || part->netTies.empty() || net <= 0) return false;
            const std::string& name = padOf(pad).name;
            return std::any_of(part->pads.begin(), part->pads.end(), [&](const core::Pad& other) { return other.net == net && tied(*part, name, other.name); });
        };
        const auto bare = [&](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad && padOf(item).type == core::PadType::Mechanical; };
        const auto onSide = [&](const CopperItem& item, int side) { return item.onLayer(side); };
        std::vector<double> low(items.size()), high(items.size()), lowY(items.size()), highY(items.size());
        for (std::size_t i = 0; i < items.size(); ++i) {
            const bool outer = onSide(items[i], 0) || onSide(items[i], board.copperLayers - 1);
            low[i] = outer ? items[i].shape.min().x : 1e300, high[i] = outer ? items[i].shape.max().x : -1e300;
            lowY[i] = outer ? items[i].shape.min().y : 1e300, highY[i] = outer ? items[i].shape.max().y : -1e300;
        }
        std::set<std::tuple<int, int, int, int, int, int>> said;
        for (const auto& [i, j] : pairsNearInX(low, high, reach, lowY, highY, [&](std::size_t x, std::size_t y) {
                 return (open[x] > kClosed || open[y] > kClosed) && (items[x].net != items[y].net || (items[x].net == 0 && items[x].kind == CopperItem::Kind::Pad && items[y].kind == CopperItem::Kind::Pad)) && items[x].sharesLayer(items[y]) && !bare(items[x]) && !bare(items[y]);
             })) {
            const CopperItem &a = items[i], &b = items[j];
            const int side = onSide(a, 0) && onSide(b, 0) ? 0 : board.copperLayers - 1;
            if (!onSide(a, side) || !onSide(b, side)) continue;
            const core::Footprint *pa = partOf(a), *pb = partOf(b);
            if (pa && pb && a.index == b.index) {
                if (rules.maskBridgesInParts || tied(*pa, padOf(a).name, padOf(b).name) || padOf(a).name.empty() || padOf(b).name.empty()) continue;
            }
            if ((pa && pa->maskBridges) || (pb && pb->maskBridges)) continue;
            if (tiedByNet(a, b.net) || tiedByNet(b, a.net)) continue;
            const bool both = open[i] > kClosed && open[j] > kClosed;
            double least = static_cast<double>(both ? rules.maskBridge : rules.maskToCopper);
            const double strip = core::distance(a.shape, b.shape) - (open[i] > kClosed ? open[i] : 0) - (open[j] > kClosed ? open[j] : 0);
            // Up to a thousandth of a millimetre into an opening is rounding of coordinates, no copper laid bare.
            const auto near = [&](double limit) { return strip + kTolerance < limit || strip < -1'000; };
            const core::RuleConstraint* ruled = nullptr;
            if (both && slivers > 0 && near(std::max(slivers, least))) {
                const core::RuleItem x = ruleItem(board, a), y = ruleItem(board, b);
                ruled = custom.find(board, "solder_mask_sliver", x, &y);
                if (ruled && ruled->min) least = *ruled->min;
            }
            if (!near(least)) continue;
            if (custom.has("bridged_mask")) {
                const core::RuleItem x = ruleItem(board, a), y = ruleItem(board, b);
                if (const core::RuleConstraint* may = custom.find(board, "bridged_mask", x, &y); may && (!may->severity || *may->severity == core::Severity::Ignore)) continue;
            }
            const auto piece = [](const CopperItem& item) { return item.kind == CopperItem::Kind::Pad ? item.padIndex : 0; };
            if (!said.insert({static_cast<int>(a.kind), a.index, piece(a), static_cast<int>(b.kind), b.index, piece(b)}).second) continue;
            const double is = std::max(0.0, strip);
            if (both) {
                add("mask_bridge", "the solder mask between " + core::describe(board, a) + " and " + core::describe(board, b) + " is " + mm(is) + " wide, the maker leaves " + mm(least) + " at least" + byRule(ruled),
                    between(a.shape, b.shape), side, is / 1e6, least / 1e6);
            } else {
                const CopperItem &pad = open[i] > kClosed ? a : b, &other = open[i] > kClosed ? b : a;
                add("mask_bridge", core::describe(board, other) + " is " + mm(is) + " from the mask opening of " + core::describe(board, pad) + ", rule is " + mm(least),
                    other.kind == CopperItem::Kind::Zone ? centreOf(pad.shape) : between(a.shape, b.shape), side, is / 1e6, least / 1e6);
            }
        }
        // An opening drawn in the mask that belongs to no pad: it must not lay bare copper of two nets.
        for (const core::PlacedGraphic& placed : core::placedGraphics(board)) {
            const core::FootprintGraphic& graphic = *placed.graphic;
            if (graphic.layer != core::DrawLayer::Mask || graphic.kind == core::FootprintGraphic::Kind::Text || placed.points.empty()) continue;
            const core::Footprint* part = placed.footprint >= 0 ? &board.footprints[static_cast<std::size_t>(placed.footprint)] : nullptr;
            if (part && part->maskBridges) continue;
            const int side = placed.back ? board.copperLayers - 1 : 0;
            const std::vector<Shape> shapes = shapesOf(placed);
            std::map<int, const CopperItem*> bared;
            for (const CopperItem& item : items) {
                if (item.net <= 0 || !onSide(item, side)) continue;
                if (part && item.kind == CopperItem::Kind::Pad && item.index == placed.footprint &&
                    std::any_of(bared.begin(), bared.end(), [&](const auto& one) { return partOf(*one.second) == part && tied(*part, padOf(*one.second).name, padOf(item).name); })) continue;
                if (std::any_of(shapes.begin(), shapes.end(), [&](const Shape& shape) { return boxesNear(shape, item.shape, 0) && core::distance(shape, item.shape) <= 0; })) bared.emplace(item.net, &item);
            }
            if (bared.size() < 2) continue;
            const CopperItem &a = *bared.begin()->second, &b = *std::next(bared.begin())->second;
            add("mask_bridge", "an opening drawn in the mask lays bare " + core::describe(board, a) + " (" + board.nets[a.net].name + ") and " + core::describe(board, b) + " (" + board.nets[b.net].name + ")",
                placed.points[0], side, 0, 0);
        }
    }

    // Parts to be placed without a manufacturer part number: the bill of materials cannot be ordered from.
    if (severityOf(board, "missing_mpn") != core::Severity::Ignore) {
        for (const core::Footprint& footprint : board.footprints) {
            const auto mpn = footprint.fields.find("mpn");
            if (!footprint.doNotPlace && !footprint.pads.empty() && (mpn == footprint.fields.end() || mpn->second.empty())) {
                add("missing_mpn", footprint.reference + " (" + footprint.value + ") has no manufacturer part number", footprint.position, -1, 0, 0);
            }
        }
    }

    // The rest of the bill of materials: who makes the part, where it is bought, and one number for one part.
    for (const auto& [type, field, what] : {std::tuple<const char*, const char*, const char*>{"missing_manufacturer", "manufacturer", "names no manufacturer"},
                                            {"missing_supplier", "supplier_pn", "has no supplier part number"}}) {
        if (severityOf(board, type) == core::Severity::Ignore) continue;
        for (const core::Footprint& footprint : board.footprints) {
            const auto found = footprint.fields.find(field);
            if (!footprint.doNotPlace && !footprint.pads.empty() && (found == footprint.fields.end() || found->second.empty())) {
                add(type, footprint.reference + " (" + footprint.value + ") " + what, footprint.position, -1, 0, 0);
            }
        }
    }
    // Against the suppliers' offers kept with the board (fetched or read from a table): a part number no
    // supplier has - often a typing error - and one nobody has in stock.
    if (!board.offers.empty() && severityOf(board, "mpn_not_offered") != core::Severity::Ignore) {
        for (const core::Footprint& footprint : board.footprints) {
            if (footprint.doNotPlace || footprint.pads.empty()) continue;
            const auto field = [&](const char* key) {
                const auto found = footprint.fields.find(key);
                return found == footprint.fields.end() ? std::string() : found->second;
            };
            const std::string mpn = field("mpn"), sku = field("supplier_pn");
            if (mpn.empty() && sku.empty()) continue;
            bool offered = false, inStock = false;
            for (const core::Offer& offer : board.offers) {
                if ((!mpn.empty() && offer.mpn == mpn) || (!sku.empty() && offer.sku == sku)) {
                    offered = true;
                    inStock = inStock || offer.stock != 0;   // -1: not known, taken as there
                }
            }
            const std::string number = mpn.empty() ? sku : mpn;
            if (!offered) {
                add("mpn_not_offered", footprint.reference + " (" + footprint.value + "): no supplier offers " + number + " - check the part number", footprint.position, -1, 0, 0);
            } else if (!inStock) {
                add("mpn_not_offered", footprint.reference + " (" + footprint.value + "): no supplier has " + number + " in stock", footprint.position, -1, 0, 0);
            }
        }
    }
    if (severityOf(board, "mpn_conflict") != core::Severity::Ignore) {
        std::map<std::string, const core::Footprint*> first;
        for (const core::Footprint& footprint : board.footprints) {
            const auto mpn = footprint.fields.find("mpn");
            if (mpn == footprint.fields.end() || mpn->second.empty()) continue;
            const auto [seen, fresh] = first.emplace(mpn->second, &footprint);
            if (!fresh && (seen->second->value != footprint.value || seen->second->name != footprint.name)) {
                add("mpn_conflict", footprint.reference + " (" + footprint.value + ", " + footprint.name + ") has the part number " + mpn->second + " of " +
                    seen->second->reference + " (" + seen->second->value + ", " + seen->second->name + ")", footprint.position, -1, 0, 0);
            }
        }
    }

    // The paste stencil: paste leaves an opening only when its floor is large against its walls.
    // The area ratio is the area of the opening over the area of its walls, 0.66 at least (IPC-7525).
    if (rules.stencilThickness > 0 && (severityOf(board, "paste_ratio") != core::Severity::Ignore || severityOf(board, "paste_aspect") != core::Severity::Ignore)) {
        const double pi = 3.14159265358979323846, thick = static_cast<double>(rules.stencilThickness);
        const auto least = [](double value) {
            char text[32];
            std::snprintf(text, sizeof text, "%.2f", value);
            return std::string(text);
        };
        for (const core::Footprint& footprint : board.footprints) {
            for (const core::Pad& pad : footprint.pads) {
                if (!board.hasPaste(footprint, pad)) continue;
                const double shrink = static_cast<double>(board.pasteShrinkOf(footprint, pad));
                const double w = static_cast<double>(pad.width) - 2 * shrink, h = static_cast<double>(pad.height) - 2 * shrink;
                if (w <= 0 || h <= 0) continue;
                // The floor of the opening and the length of its walls, by the shape of the pad.
                double area = w * h, around = 2 * (w + h);
                const double low = std::min(w, h);
                if (pad.shape == core::PadShape::Circle) { area = pi * low * low / 4; around = pi * low; }
                else if (pad.shape == core::PadShape::Oval || pad.shape == core::PadShape::RoundRect) {
                    const double r = pad.shape == core::PadShape::Oval ? low / 2 : std::clamp(pad.cornerRatio, 0.0, 0.5) * low;
                    area -= (4 - pi) * r * r;
                    around -= (8 - 2 * pi) * r;
                } else if (pad.shape == core::PadShape::Polygon && pad.outline.size() >= 3) {
                    double twice = 0, length = 0;
                    for (std::size_t i = 0; i < pad.outline.size(); ++i) {
                        const core::Point a = pad.outline[i], b = pad.outline[(i + 1) % pad.outline.size()];
                        twice += static_cast<double>(a.x) * static_cast<double>(b.y) - static_cast<double>(b.x) * static_cast<double>(a.y);
                        length += std::hypot(static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y));
                    }
                    // Pulled in by the shrink: the area loses a band along the outline.
                    area = std::max(0.0, std::abs(twice) / 2 - shrink * length);
                    around = length;
                }
                const core::Point at = core::padPosition(footprint, pad);
                const int layer = (footprint.side == core::Side::Back) != pad.opposite ? board.copperLayers - 1 : 0;
                char number[32];
                const double ratio = area / (around * thick);
                if (ratio + 1e-9 < rules.pasteAreaRatio) {
                    std::snprintf(number, sizeof number, "%.2f", ratio);
                    add("paste_ratio", "the paste opening of pad " + footprint.reference + "." + pad.name + " has the area ratio " + number + " with a stencil " +
                        mm(thick) + " thick, " + least(rules.pasteAreaRatio) + " is the least", at, layer, ratio, rules.pasteAreaRatio);
                }
                // The aspect ratio: the opening is at least one and a half times as wide as the stencil is thick.
                if (low / thick + 1e-9 < rules.pasteAspectRatio) {
                    std::snprintf(number, sizeof number, "%.2f", low / thick);
                    add("paste_aspect", "the paste opening of pad " + footprint.reference + "." + pad.name + " is " + mm(low) + " wide, " + number +
                        " times the stencil " + mm(thick) + " thick, " + least(rules.pasteAspectRatio) + " is the least", at, layer, low / thick, rules.pasteAspectRatio);
                }
            }
        }
    }
    if (severityOf(board, "paste_outside") != core::Severity::Ignore) {
        for (const core::Footprint& footprint : board.footprints) {
            for (const core::Pad& pad : footprint.pads) {
                if (!board.hasPaste(footprint, pad) || board.pasteShrinkOf(footprint, pad) >= 0) continue;
                add("paste_outside", "the paste opening of pad " + footprint.reference + "." + pad.name + " is " + mm(static_cast<double>(-board.pasteShrinkOf(footprint, pad))) +
                    " larger than the pad on each side", core::padPosition(footprint, pad),
                    (footprint.side == core::Side::Back) != pad.opposite ? board.copperLayers - 1 : 0, 0, 0);
            }
        }
    }

    // Each finding gets its weight; what the rules say to ignore is left out.
    std::vector<Violation> kept;
    report.unconnected = 0;
    for (Violation& violation : report.violations) {
        violation.severity = severityOf(board, violation.type);
        // A rule may weigh what it finds itself: (severity warning).
        for (const core::CustomRules::Rule& rule : custom.rules()) {
            if (rule.severity && violation.severity != core::Severity::Ignore &&
                (violation.message.find("(rule " + rule.name + ")") != std::string::npos || violation.message.find("the rule " + rule.name + " asks") != std::string::npos)) violation.severity = *rule.severity;
        }
        const bool lookedAt = std::any_of(board.rules.excluded.begin(), board.rules.excluded.end(), [&](const core::Rules::Excluded& excluded) {
            return excluded.type == violation.type && std::abs(excluded.at.x - violation.at.x) <= 10'000 && std::abs(excluded.at.y - violation.at.y) <= 10'000;
        });
        if (lookedAt && violation.severity != core::Severity::Ignore) {
            ++report.excluded;
            continue;
        }
        if (violation.severity != core::Severity::Ignore) {
            report.unconnected += violation.type == "unconnected";
            kept.push_back(std::move(violation));
        }
    }
    report.violations = std::move(kept);
    return report;
}

}  // namespace ctrleda::drc
