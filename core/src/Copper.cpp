#include "ctrleda/core/Copper.h"

#include "BoxGrid.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>

namespace ctrleda::core {
namespace {

int findRoot(std::vector<int>& parent, int i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

}  // namespace

Shape padShape(const Footprint& footprint, const Pad& pad) {
    const Vec2 centre = toVec(padPosition(footprint, pad));
    const double w = static_cast<double>(pad.width);
    const double h = static_cast<double>(pad.height);
    const double angle = padRotation(footprint, pad);

    if (pad.shape == PadShape::Polygon && pad.outline.size() >= 3) {
        std::vector<Vec2> corners;
        for (Point p : padCorners(footprint, pad)) corners.push_back(toVec(p));
        return Shape::polygon(corners);
    }
    if (pad.shape == PadShape::Circle || (pad.shape == PadShape::Oval && w == h)) {
        return Shape::circle(centre, std::min(w, h) / 2);
    }
    if (pad.shape == PadShape::Oval) {
        // A stadium: a segment along the long side, thickened by half the short side.
        const double radius = std::min(w, h) / 2;
        const double half = (std::max(w, h) - std::min(w, h)) / 2;
        const double direction = (angle + (w >= h ? 0.0 : 90.0)) * 3.14159265358979323846 / 180.0;
        const Vec2 d = {std::cos(direction) * half, std::sin(direction) * half};
        return Shape::capsule({centre.x - d.x, centre.y - d.y}, {centre.x + d.x, centre.y + d.y}, radius);
    }
    // Rectangles at multiples of 90 degrees are boxes. At any other angle a plain rectangle is the
    // polygon of its four corners, and one with round corners the polygon around its outline.
    const double quarter = std::fmod(angle, 180.0);
    const double corner = pad.shape == PadShape::RoundRect ? std::clamp(pad.cornerRatio, 0.0, 0.5) * std::min(w, h) : 0.0;
    if (std::abs(quarter) < 1e-6 || std::abs(quarter - 180.0) < 1e-6) {
        return Shape::roundRect({centre.x - w / 2, centre.y - h / 2}, {centre.x + w / 2, centre.y + h / 2}, corner);
    }
    if (std::abs(quarter - 90.0) < 1e-6) {
        return Shape::roundRect({centre.x - h / 2, centre.y - w / 2}, {centre.x + h / 2, centre.y + w / 2}, corner);
    }
    if (corner <= 0) {
        std::vector<Vec2> corners;
        for (Point p : padCorners(footprint, pad)) corners.push_back(toVec(p));
        return Shape::polygon(corners);
    }
    // Round corners at any other angle: the outline itself, each corner an arc of six short sides laid
    // around the true arc, so the shape is never smaller than the pad and larger by under a hundredth
    // of the corner radius.
    const double pi = 3.14159265358979323846;
    const double turn = angle * pi / 180.0, cosTurn = std::cos(turn), sinTurn = std::sin(turn);
    const int steps = 6;
    const double step = pi / 2 / steps, around = corner / std::cos(step / 2);
    const double middles[4][2] = {{w / 2 - corner, h / 2 - corner}, {-(w / 2 - corner), h / 2 - corner},
                                  {-(w / 2 - corner), -(h / 2 - corner)}, {w / 2 - corner, -(h / 2 - corner)}};
    std::vector<Vec2> outline;
    for (int quarterTurn = 0; quarterTurn < 4; ++quarterTurn) {
        for (int k = 0; k < steps; ++k) {
            const double at = quarterTurn * pi / 2 + (k + 0.5) * step;
            const double x = middles[quarterTurn][0] + around * std::cos(at), y = middles[quarterTurn][1] + around * std::sin(at);
            outline.push_back({centre.x + x * cosTurn - y * sinTurn, centre.y + x * sinTurn + y * cosTurn});
        }
    }
    return Shape::polygon(outline);
}

Shape padShape(const Board& board, const Footprint& footprint, const Pad& pad, int layer) {
    const PadForm* form = padFormOn(board.copperLayers, footprint, pad, layer);
    if (!form) return padShape(footprint, pad);
    if (form->width <= 0 || form->height <= 0) {   // the wall of its hole
        const PadHole hole = padHole(footprint, pad);
        return Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2);
    }
    Pad there = pad;
    setForm(there, *form);
    return padShape(footprint, there);
}

BareLayers::BareLayers(const Board& board) : BareLayers(board, board.tracks, board.vias) {}

BareLayers::BareLayers(const Board& board, const std::vector<Track>& tracks, const std::vector<Via>& vias) : m_board(board) {
    const bool any = board.copperLayers > 2 && (std::any_of(vias.begin(), vias.end(), [](const Via& via) { return via.innerWhereUsed; }) ||
        std::any_of(board.footprints.begin(), board.footprints.end(), [](const Footprint& part) { return std::any_of(part.pads.begin(), part.pads.end(), [](const Pad& pad) { return pad.innerWhereUsed; }); }));
    if (!any) return;
    const int last = board.copperLayers - 1;
    for (const Track& track : tracks) if (track.net > 0 && track.layer > 0 && track.layer < last) m_tracks[{track.net, track.layer}].push_back(&track);
    for (const Zone& zone : board.zones) if (zone.net > 0 && zone.layer > 0 && zone.layer < last) m_pours[{zone.net, zone.layer}].push_back(&zone);
}

std::uint64_t BareLayers::at(Point centre, Coord reach, int net, int first, int last) const {
    std::uint64_t bare = 0;
    const Vec2 middle = toVec(centre);
    for (int layer = first + 1; layer < last && layer < 64; ++layer) {
        bool used = false;
        if (const auto tracks = m_tracks.find({net, layer}); tracks != m_tracks.end()) {
            for (const Track* track : tracks->second) {
                const double near = static_cast<double>(reach) + static_cast<double>(track->width) / 2;
                if (track->bow == 0) {
                    used = distance(middle, Shape::capsule(toVec(track->a), toVec(track->b), 0)) <= near;
                } else {
                    const std::vector<Point> way = trackPoints(*track);
                    for (std::size_t i = 1; i < way.size() && !used; ++i) used = distance(middle, Shape::capsule(toVec(way[i - 1]), toVec(way[i]), 0)) <= near;
                }
                if (used) break;
            }
        }
        if (const auto pours = m_pours.find({net, layer}); !used && pours != m_pours.end()) {
            for (const Zone* zone : pours->second) {
                used = zone->outline.size() < 3 || insidePolygon(middle, zone->outline);
                if (used) break;
            }
        }
        if (!used) bare |= std::uint64_t{1} << layer;
    }
    return bare;
}

std::uint64_t BareLayers::of(const Footprint& footprint, const Pad& pad) const {
    if (!pad.innerWhereUsed || pad.type != PadType::ThroughHole || pad.drill <= 0) return 0;
    return at(padPosition(footprint, pad), std::min(pad.width, pad.height) / 2, pad.net, 0, m_board.copperLayers - 1);
}

std::uint64_t BareLayers::of(const Via& via) const {
    if (!via.innerWhereUsed) return 0;
    const auto [first, last] = viaCopperSpan(m_board, via);
    return at(via.position, via.diameter / 2, via.net, first, last);
}

int setInnerWhereUsed(Board& board, bool pads, bool vias, bool on) {
    int changed = 0;
    const auto set = [&](bool& flag) { if (flag != on) flag = on, ++changed; };
    if (vias) for (Via& via : board.vias) set(via.innerWhereUsed);
    if (pads) for (Footprint& part : board.footprints) for (Pad& pad : part.pads) if (pad.type == PadType::ThroughHole && pad.drill > 0) set(pad.innerWhereUsed);
    return changed;
}

namespace {

// A pad or via with its hole: the wall of the hole on the layers without a pad. `others`: the shapes it has elsewhere,
// each with its layers.
void addWithWall(std::vector<CopperItem>& items, const Board& board, CopperItem item, const Shape& hole, const std::vector<std::pair<Shape, std::uint64_t>>& others) {
    const std::uint64_t every = board.copperLayers >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << std::max(board.copperLayers, 1)) - 1;
    const std::uint64_t bare = item.without;
    std::uint64_t elsewhere = 0;
    for (const auto& [shape, layers] : others) elsewhere |= layers;
    if (elsewhere != 0) item.without = bare | elsewhere | ~every;
    items.push_back(item);
    for (const auto& [shape, layers] : others) {
        if ((layers & ~bare) == 0) continue;
        item.without = ~(layers & ~bare), item.more = true, item.shape = shape;
        items.push_back(item);
    }
    if (bare == 0) return;
    item.without = ~bare, item.more = false, item.wall = true, item.shape = hole;
    items.push_back(item);
}

}  // namespace

void addPadCopper(std::vector<CopperItem>& items, const Board& board, const BareLayers& bare) {
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        const Footprint& footprint = board.footprints[f];
        for (std::size_t p = 0; p < footprint.pads.size(); ++p) {
            const Pad& pad = footprint.pads[p];
            if (pad.type == PadType::Mechanical) {
                continue;
            }
            CopperItem item;
            item.kind = CopperItem::Kind::Pad;
            item.net = pad.net;
            item.layer = padLayer(board, footprint, pad);
            item.shape = padShape(footprint, pad);
            item.index = static_cast<int>(f);
            item.padIndex = static_cast<int>(p);
            item.without = bare.of(footprint, pad);
            const PadHole hole = padHole(footprint, pad);
            std::vector<std::pair<Shape, std::uint64_t>> others;
            if (!pad.forms.empty()) {
                std::vector<std::pair<const PadForm*, std::uint64_t>> forms;
                for (int layer = 0; layer < board.copperLayers && layer < 64; ++layer) {
                    const PadForm* form = padFormOn(board.copperLayers, footprint, pad, layer);
                    if (!form || *form == formOf(pad)) continue;
                    const std::uint64_t bit = std::uint64_t{1} << layer;
                    if (form->width <= 0 || form->height <= 0) { item.without |= bit; continue; }
                    const auto known = std::find_if(forms.begin(), forms.end(), [&](const auto& one) { return *one.first == *form; });
                    if (known == forms.end()) forms.push_back({form, bit});
                    else known->second |= bit;
                }
                for (const auto& [form, on] : forms) {
                    Pad there = pad;
                    setForm(there, *form);
                    others.push_back({padShape(footprint, there), on});
                }
            }
            addWithWall(items, board, item, hole.slot() ? Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2) : Shape::circle(toVec(hole.a), static_cast<double>(hole.width) / 2), others);
        }
    }
}

void addTrackCopper(std::vector<CopperItem>& items, const std::vector<Track>& tracks) {
    for (std::size_t t = 0; t < tracks.size(); ++t) {
        const Track& track = tracks[t];
        CopperItem item;
        item.kind = CopperItem::Kind::Track;
        item.net = track.net;
        item.layer = track.layer;
        item.index = static_cast<int>(t);
        if (track.bow == 0) {
            item.shape = Shape::capsule(toVec(track.a), toVec(track.b), static_cast<double>(track.width) / 2);
            items.push_back(item);
            continue;
        }
        // An arc: a piece of copper for each short chord of it, all of the same track.
        const std::vector<Point> way = trackPoints(track);
        for (std::size_t i = 1; i < way.size(); ++i) {
            item.shape = Shape::capsule(toVec(way[i - 1]), toVec(way[i]), static_cast<double>(track.width) / 2);
            items.push_back(item);
        }
    }
}

void addViaCopper(std::vector<CopperItem>& items, const Board& board, const std::vector<Via>& vias, const BareLayers& bare) {
    for (std::size_t v = 0; v < vias.size(); ++v) {
        const Via& via = vias[v];
        CopperItem item;
        item.kind = CopperItem::Kind::Via;
        item.net = via.net;
        item.layer = -1;
        if (!viaIsThrough(board, via) || via.backDrill > 0) {
            const auto [first, last] = viaCopperSpan(board, via);
            item.firstLayer = first;
            item.lastLayer = last;
        }
        item.shape = Shape::circle(toVec(via.position), static_cast<double>(via.diameter) / 2);
        item.index = static_cast<int>(v);
        item.without = bare.of(via);
        std::map<Coord, std::uint64_t> sizes;
        if (!via.sizes.empty()) {
            const auto [first, last] = viaCopperSpan(board, via);
            for (int layer = first; layer <= last && layer < 64; ++layer) {
                const Coord there = viaDiameterOn(board, via, layer);
                if (there <= 0) item.without |= std::uint64_t{1} << layer;
                else if (there != via.diameter) sizes[there] |= std::uint64_t{1} << layer;
            }
        }
        std::vector<std::pair<Shape, std::uint64_t>> others;
        for (const auto& [across, on] : sizes) others.push_back({Shape::circle(toVec(via.position), static_cast<double>(across) / 2), on});
        addWithWall(items, board, item, Shape::circle(toVec(via.position), static_cast<double>(via.drill) / 2), others);
    }
}

std::vector<CopperItem> collectCopper(const Board& board, bool pours) {
    std::vector<CopperItem> items;
    const BareLayers bare(board);
    addPadCopper(items, board, bare);
    addTrackCopper(items, board.tracks);
    addViaCopper(items, board, board.vias, bare);
    for (std::size_t z = 0; pours && z < board.zones.size(); ++z) {
        const Zone& zone = board.zones[z];
        for (std::size_t f = 0; f < zone.fill.size(); ++f) {
            CopperItem item;
            item.kind = CopperItem::Kind::Zone;
            item.net = zone.net;
            item.layer = zone.layer;
            item.shape = Shape::capsule(toVec(zone.fill[f].first), toVec(zone.fill[f].second),
                                        static_cast<double>(zone.minWidth) / 2);
            item.index = static_cast<int>(z);
            item.padIndex = static_cast<int>(f);
            items.push_back(item);
        }
    }
    return items;
}

std::vector<Shape> mechanicalHoles(const Board& board) {
    std::vector<Shape> holes;
    for (const Footprint& footprint : board.footprints) {
        for (const Pad& pad : footprint.pads) {
            if (pad.type == PadType::Mechanical && pad.drill > 0) {
                const PadHole hole = padHole(footprint, pad);
                holes.push_back(Shape::capsule(toVec(hole.a), toVec(hole.b), static_cast<double>(hole.width) / 2));
            }
        }
    }
    return holes;
}

std::optional<Coord> ownClearance(const Board& board, const CopperItem& a) {
    return a.kind == CopperItem::Kind::Pad ? board.footprints[static_cast<std::size_t>(a.index)].pads[static_cast<std::size_t>(a.padIndex)].clearance : std::nullopt;
}

std::optional<Coord> ownClearance(const Board& board, const CopperItem& a, const CopperItem& b) {
    const std::optional<Coord> one = ownClearance(board, a), two = ownClearance(board, b);
    return one && two ? std::optional<Coord>(std::max(*one, *two)) : one ? one : two;
}

std::string describe(const Board& board, const CopperItem& item) {
    switch (item.kind) {
        case CopperItem::Kind::Pad: {
            const Footprint& footprint = board.footprints[item.index];
            return "pad " + footprint.reference + "." + footprint.pads[item.padIndex].name;
        }
        case CopperItem::Kind::Track:
            return "track " + std::to_string(item.index);
        case CopperItem::Kind::Via:
            return "via " + std::to_string(item.index);
        case CopperItem::Kind::Zone:
            return "zone " + std::to_string(item.index);
    }
    return {};
}

Connectivity findConnectivity(const Board& board) { return findConnectivity(board, -1); }

Connectivity findConnectivity(const Board& board, int onlyNet) {
    Connectivity result;
    result.items = collectCopper(board);
    const int count = static_cast<int>(result.items.size());
    std::vector<int> parent(count);
    std::iota(parent.begin(), parent.end(), 0);

    // Only copper of the same net is joined here: copper of different nets
    // that touches is a short circuit, which the design rule check reports.
    std::map<int, std::vector<int>> byNet;
    for (int i = 0; i < count; ++i) {
        if (result.items[i].net > 0 && (onlyNet < 0 || result.items[i].net == onlyNet)) {
            byNet[result.items[i].net].push_back(i);
        }
    }
    // The boxes of the shapes once (a polygon's box walks all its corners).
    std::vector<Vec2> low(count), high(count);
    for (int i = 0; i < count; ++i) {
        low[i] = result.items[i].shape.min();
        high[i] = result.items[i].shape.max();
    }
    for (const auto& [net, members] : byNet) {
        // Pairs whose boxes meet. They are joined in the order every pair used to be tried in, so that each group keeps
        // the same root whatever finds the pairs, and what is built on the groups (airwires) stays the same. Two that
        // are in one group already are not measured again: of a pour nearly all are.
        if (members.size() < 2) continue;
        double extent = 0;
        for (int i : members) extent += std::max(high[i].x - low[i].x, high[i].y - low[i].y);
        BoxGrid grid(std::clamp(extent / static_cast<double>(members.size()), 0.2e6, 5e6), members.size());
        for (std::size_t m = 0; m < members.size(); ++m) grid.add(static_cast<int>(m), low[members[m]], high[members[m]]);
        for (std::size_t a = 0; a < members.size(); ++a) {
            const int i = members[a];
            const CopperItem& first = result.items[i];
            const auto wanted = [&](int b) {
                if (static_cast<std::size_t>(b) <= a) return false;
                const int j = members[static_cast<std::size_t>(b)];
                return low[j].x <= high[i].x + 1 && low[i].x <= high[j].x + 1 && low[i].y <= high[j].y + 1 && low[j].y <= high[i].y + 1 &&
                       first.sharesLayer(result.items[j]) && findRoot(parent, i) != findRoot(parent, j);
            };
            for (const int b : grid.around({low[i].x - 1, low[i].y - 1}, {high[i].x + 1, high[i].y + 1}, wanted)) {
                const int j = members[static_cast<std::size_t>(b)];
                const CopperItem& second = result.items[j];
                const int from = findRoot(parent, i), to = findRoot(parent, j);
                if (from != to && distance(first.shape, second.shape) <= 1.0) parent[from] = to;
            }
        }
    }
    // The wall of a hole and its other shapes stand right behind the pad they are a part of.
    for (int i = 1; i < count; ++i) if ((result.items[i].wall || result.items[i].more) && result.items[i].net > 0) parent[findRoot(parent, i)] = findRoot(parent, i - 1);
    // Pads a part joins inside itself.
    std::map<std::pair<int, std::string>, int> firstOf;   // footprint and group -> an item of it
    for (int i = 0; i < count; ++i) {
        const CopperItem& item = result.items[i];
        if (item.kind != CopperItem::Kind::Pad || item.net <= 0 || (onlyNet >= 0 && item.net != onlyNet)) continue;
        const Footprint& part = board.footprints[item.index];
        if (part.jumpers.empty() && !part.sameNamesJoined) continue;
        const std::string& name = part.pads[item.padIndex].name;
        if (name.empty()) continue;
        std::vector<std::string> groups;
        if (part.sameNamesJoined) groups.push_back("=" + name);
        for (std::size_t g = 0; g < part.jumpers.size(); ++g) {
            if (std::find(part.jumpers[g].begin(), part.jumpers[g].end(), name) != part.jumpers[g].end()) groups.push_back("#" + std::to_string(g));
        }
        for (const std::string& group : groups) {
            const auto [place, added] = firstOf.try_emplace({item.index, group + ":" + std::to_string(item.net)}, i);
            if (!added) parent[findRoot(parent, i)] = findRoot(parent, place->second);
        }
    }
    result.group.resize(count);
    for (int i = 0; i < count; ++i) {
        result.group[i] = findRoot(parent, i);
    }
    return result;
}

std::vector<Airwire> findAirwires(const Board& board) {
    const Connectivity connectivity = findConnectivity(board);
    // Pads of each net, by conductor.
    std::map<int, std::map<int, std::vector<int>>> islands;
    for (std::size_t i = 0; i < connectivity.items.size(); ++i) {
        const CopperItem& item = connectivity.items[i];
        if (item.kind == CopperItem::Kind::Pad && item.net > 0 && !item.wall) {
            islands[item.net][connectivity.group[i]].push_back(static_cast<int>(i));
        }
    }

    std::vector<Airwire> airwires;
    for (const auto& [net, groups] : islands) {
        if (groups.size() < 2) {
            continue;
        }
        // The islands not joined yet, each with its shortest wire to what is joined so far.
        struct Open {
            const std::vector<int>* pads;
            double best = 1e300;
            int from = 0, to = 0;
        };
        std::vector<Open> open;
        for (const auto& [group, pads] : groups) open.push_back({&pads});
        std::map<int, Vec2> place;
        for (const auto& [group, pads] : groups) {
            for (int pad : pads) {
                const Footprint& part = board.footprints[connectivity.items[pad].index];
                place[pad] = toVec(padPosition(part, part.pads[connectivity.items[pad].padIndex]));
            }
        }
        // Grow one tree: always add the island nearest to what is joined so far. Only the pads joined last can bring
        // another nearer.
        std::vector<int> fresh = *open.front().pads;
        open.erase(open.begin());
        while (!open.empty()) {
            for (Open& one : open) {
                for (int from : fresh) {
                    const Vec2 a = place.at(from);
                    for (int to : *one.pads) {
                        const Vec2 b = place.at(to);
                        const double d = std::hypot(a.x - b.x, a.y - b.y);
                        if (d < one.best) one.best = d, one.from = from, one.to = to;
                    }
                }
            }
            const auto nearest = std::min_element(open.begin(), open.end(), [](const Open& a, const Open& b) { return a.best < b.best; });
            const int bestFrom = nearest->from, bestTo = nearest->to;
            const CopperItem& from = connectivity.items[bestFrom];
            const CopperItem& to = connectivity.items[bestTo];
            Airwire wire;
            wire.net = net;
            wire.fromFootprint = from.index;
            wire.fromPad = from.padIndex;
            wire.toFootprint = to.index;
            wire.toPad = to.padIndex;
            wire.from = padPosition(board.footprints[from.index], board.footprints[from.index].pads[from.padIndex]);
            wire.to = padPosition(board.footprints[to.index], board.footprints[to.index].pads[to.padIndex]);
            airwires.push_back(wire);
            fresh = *nearest->pads;
            open.erase(nearest);
        }
    }
    return airwires;
}

}  // namespace ctrleda::core
