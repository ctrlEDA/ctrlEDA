#include "ctrleda/core/Calc.h"
#include "ctrleda/core/Length.h"
#include <tuple>

#include "ctrleda/core/Copper.h"

#include <algorithm>

#include <cmath>
#include <stdexcept>
#include <map>
#include <set>

namespace ctrleda::core {

double netLength(const Board& board, int net) {
    double length = 0;
    for (const Track& track : board.tracks) {
        if (track.net == net && !track.teardrop) {
            length += trackLength(track);
        }
    }
    if (length > 0) for (const Footprint& footprint : board.footprints) for (const Pad& pad : footprint.pads) if (pad.net == net) length += static_cast<double>(pad.dieLength);
    return length;
}

double delayPerMm(const Board& board, int layer, Coord width) {
    constexpr double kPerMm = 1000.0 / 299.792458;  // ps for a millimetre in air
    const TrackSurround around = trackSurround(board, layer);
    const double epsilon = around.epsilon > 0 ? around.epsilon : 4.5;
    if (around.stripline) return kPerMm * std::sqrt(epsilon);
    // A microstrip: part of its field is in the air over it.
    const double h = static_cast<double>(around.height > 0 ? around.height : board.thickness), w = std::max(1.0, static_cast<double>(width));
    double effective = (epsilon + 1) / 2 + (epsilon - 1) / 2 / std::sqrt(1 + 12 * h / w);
    if (w < h) effective += (epsilon - 1) / 2 * 0.04 * (1 - w / h) * (1 - w / h);
    return kPerMm * std::sqrt(effective);
}

double delayPerMm(const Board& board, int net, int layer, Coord width) {
    if (const TuningProfile* profile = board.tuningProfileOf(net)) {
        if (const TuningProfile::Layer* there = profile->on(layer); there && there->delay > 0) return there->delay;
    }
    return delayPerMm(board, layer, width);
}

namespace {

// How deep the middle of each copper layer lies, and the time through a millimetre of the board, ps.
struct Depths {
    std::vector<double> of;
    double perMm = 0;
    explicit Depths(const Board& board) {
        double down = 0, weighed = 0, dielectric = 0;
        for (const Board::StackLayer& layer : stackupOf(board)) {
            const double t = static_cast<double>(layer.thickness);
            if (layer.copper) of.push_back(down + t / 2);
            else weighed += calc::permittivityAt(layer.epsilon, layer.loss, layer.measuredAt, board.signalFrequency).real() * t, dielectric += t;
            down += t;
        }
        perMm = 1000.0 / 299.792458 * std::sqrt(dielectric > 0 ? weighed / dielectric : 4.5);
    }
    double between(int a, int b) const {
        const int last = static_cast<int>(of.size()) - 1;
        return last < 0 ? 0 : std::abs(of[static_cast<std::size_t>(std::clamp(a, 0, last))] - of[static_cast<std::size_t>(std::clamp(b, 0, last))]);
    }
};

double viaDelay(const Depths& depths, const TuningProfile* profile, int from, int to) {
    if (profile) {
        for (const TuningProfile::Via& via : profile->vias) if ((via.from == from && via.to == to) || (via.from == to && via.to == from)) return via.delay;
        if (profile->viaDelay > 0) return depths.between(from, to) / 1e6 * profile->viaDelay;
    }
    return depths.between(from, to) / 1e6 * depths.perMm;
}

}  // namespace

double netDelay(const Board& board, int net) {
    std::map<std::pair<int, Coord>, double> per;
    double delay = 0;
    for (const Track& track : board.tracks) {
        if (track.net != net || track.teardrop) continue;
        const auto [known, added] = per.try_emplace({track.layer, track.width}, 0.0);
        if (added) known->second = delayPerMm(board, net, track.layer, track.width);
        delay += trackLength(track) / 1e6 * known->second;
    }
    // Vias: from the highest to the lowest layer a track of the net meets them on.
    const Depths depths(board);
    const TuningProfile* profile = board.tuningProfileOf(net);
    for (const Via& via : board.vias) {
        if (via.net != net) continue;
        int high = -1, low = -1;
        for (const Track& track : board.tracks) {
            if (track.net != net || track.teardrop || !viaOnLayer(board, via, track.layer)) continue;
            const double reach = static_cast<double>(std::max(viaDiameterOn(board, via, track.layer), via.drill)) / 2;
            // Also where it sits on the middle of a track.
            if (track.bow == 0 ? distance(Shape::capsule(toVec(track.a), toVec(track.b), 0), Shape::circle(toVec(via.position), 0)) > reach
                               : std::min(std::hypot(static_cast<double>(track.a.x - via.position.x), static_cast<double>(track.a.y - via.position.y)), std::hypot(static_cast<double>(track.b.x - via.position.x), static_cast<double>(track.b.y - via.position.y))) > reach) continue;
            high = high < 0 ? track.layer : std::min(high, track.layer);
            low = std::max(low, track.layer);
        }
        if (high >= 0 && low > high) delay += viaDelay(depths, profile, high, low);
    }
    if (delay > 0) for (const Footprint& footprint : board.footprints) for (const Pad& pad : footprint.pads) if (pad.net == net) delay += pad.dieDelay;
    return delay;
}

std::vector<DiffPair> findDiffPairs(const Board& board) {
    // The endings of the two halves, the longer ones first so that "DP" is not taken for "P".
    static const std::pair<const char*, const char*> endings[] = {{"_DP", "_DM"}, {"_D+", "_D-"}, {"DP", "DM"}, {"D+", "D-"}, {"_P", "_N"},
                                                                 {"_+", "_-"},   {"+", "-"},     {"P", "N"}};
    const auto upper = [](std::string text) {
        for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return text;
    };
    std::map<std::string, int> byName;
    for (std::size_t net = 1; net < board.nets.size(); ++net) {
        byName[upper(board.nets[net].name)] = static_cast<int>(net);
    }
    std::vector<DiffPair> pairs;
    std::vector<char> taken(board.nets.size(), 0);
    for (std::size_t net = 1; net < board.nets.size(); ++net) {
        if (taken[net]) continue;
        const std::string name = upper(board.nets[net].name);
        for (const auto& [plus, minus] : endings) {
            const std::string ending = plus;
            if (name.size() <= ending.size() || name.compare(name.size() - ending.size(), ending.size(), ending) != 0) {
                continue;
            }
            const std::string stem = name.substr(0, name.size() - ending.size());
            // A bare letter is only an ending after something that is not a letter going on: "CLKP" yes, "STOP" is no pair
            // unless there is a "STON" too, which the lookup below decides.
            const auto other = byName.find(stem + minus);
            if (other == byName.end() || taken[static_cast<std::size_t>(other->second)] || other->second == static_cast<int>(net)) {
                continue;
            }
            DiffPair pair;
            pair.positive = static_cast<int>(net);
            pair.negative = other->second;
            // The shared name as it is written on the board, without the ending and a trailing underscore.
            pair.name = board.nets[net].name.substr(0, stem.size());
            while (!pair.name.empty() && (pair.name.back() == '_' || pair.name.back() == '-')) pair.name.pop_back();
            taken[net] = taken[static_cast<std::size_t>(other->second)] = 1;
            pairs.push_back(pair);
            break;
        }
    }
    return pairs;
}

std::vector<int> signalThrough(const Board& board, int net) {
    std::vector<int> way{net};
    std::set<int> poured;
    for (const Zone& zone : board.zones) poured.insert(zone.net);
    std::map<int, int> pads;
    for (const Footprint& footprint : board.footprints) for (const Pad& pad : footprint.pads) if (pad.net > 0) ++pads[pad.net];
    for (std::size_t at = 0; at < way.size() && way.size() < 8; ++at) {
        for (const Footprint& footprint : board.footprints) {
            if (footprint.pads.size() != 2 || footprint.pads[0].net <= 0 || footprint.pads[1].net <= 0) continue;
            const std::string prefix = footprint.reference.substr(0, footprint.reference.find_first_of("0123456789?"));
            if (prefix != "R" && prefix != "L" && prefix != "FB" && prefix != "C") continue;
            const int one = footprint.pads[0].net, two = footprint.pads[1].net;
            const int next = one == way[at] ? two : two == way[at] ? one : 0;
            if (next <= 0 || poured.count(next) || pads[next] > 4 || std::find(way.begin(), way.end(), next) != way.end()) continue;
            way.push_back(next);
        }
    }
    return way;
}

std::vector<int> chainNets(const Board& board, const NetChain& chain) {
    std::vector<int> nets;
    for (const std::string& name : chain.nets) if (const int net = board.findNet(name); net > 0) nets.push_back(net);
    return nets;
}

ChainPath chainPath(const Board& board, const NetChain& chain) {
    ChainPath path;
    const std::vector<int> list = chainNets(board, chain);
    const std::set<int> nets(list.begin(), list.end());
    const Depths depths(board);

    // Nodes: a pad (all its layers in one), a via on each of its layers, and every other place where tracks meet.
    struct Node { Point at; int layer; };
    struct Edge { int a, b; double length, delay; };
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::map<std::pair<int, int>, int> padNode;                 // footprint, pad
    std::map<int, std::pair<double, double>> dies;              // what is inside the package behind a pad: length, delay
    std::map<std::tuple<Coord, Coord, int>, int> pointNode;
    const auto add = [&](Point at, int layer) { nodes.push_back({at, layer}); return static_cast<int>(nodes.size()) - 1; };
    struct Copper { int net; int layer; Shape shape; int node; };   // of pads (layer -1: all) and vias
    std::vector<Copper> lands;
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        const Footprint& footprint = board.footprints[f];
        for (std::size_t p = 0; p < footprint.pads.size(); ++p) {
            if (!nets.count(footprint.pads[p].net)) continue;
            const Pad& pad = footprint.pads[p];
            const int layer = padLayer(board, footprint, pad), node = add(padPosition(footprint, pad), layer);
            padNode[{static_cast<int>(f), static_cast<int>(p)}] = node;
            if (pad.dieLength > 0 || pad.dieDelay > 0) dies[node] = {static_cast<double>(pad.dieLength), pad.dieDelay};
            for (int l = 0; l < board.copperLayers; ++l) if (layer < 0 || layer == l) lands.push_back({pad.net, l, padShape(board, footprint, pad, l), node});
        }
    }
    for (std::size_t v = 0; v < board.vias.size(); ++v) {
        const Via& via = board.vias[v];
        if (!nets.count(via.net)) continue;
        int before = -1;
        for (int l = viaFirstLayer(board, via); l <= viaLastLayer(board, via); ++l) {
            const int node = add(via.position, l);
            lands.push_back({via.net, l, Shape::circle(toVec(via.position), static_cast<double>(std::max(viaDiameterOn(board, via, l), via.drill)) / 2), node});
            if (before >= 0) edges.push_back({before, node, 0, viaDelay(depths, board.tuningProfileOf(via.net), l - 1, l)});
            before = node;
        }
    }
    const auto nodeAt = [&](int net, Point at, int layer) {
        for (const Copper& land : lands) if (land.net == net && land.layer == layer && distance(land.shape, Shape::circle(toVec(at), 0)) <= 0) return land.node;
        const auto [there, added] = pointNode.try_emplace({at.x, at.y, layer}, -1);
        if (added) there->second = add(at, layer);
        return there->second;
    };
    std::map<std::tuple<int, int, Coord>, double> speed;
    for (const Track& track : board.tracks) {
        if (!nets.count(track.net) || track.teardrop) continue;
        const auto [per, fresh] = speed.try_emplace({track.net, track.layer, track.width}, 0.0);
        if (fresh) per->second = delayPerMm(board, track.net, track.layer, track.width);
        // Where another track ends on its middle, or a land sits there, it is cut in two.
        std::vector<std::pair<double, int>> along;   // how far from its beginning, in parts of its length; the node
        const double whole = trackLength(track), dx = static_cast<double>(track.b.x - track.a.x), dy = static_cast<double>(track.b.y - track.a.y), square = dx * dx + dy * dy;
        along.push_back({0, nodeAt(track.net, track.a, track.layer)}), along.push_back({1, nodeAt(track.net, track.b, track.layer)});
        if (track.bow == 0 && square > 0) {
            const auto cut = [&](Point at, double reach, int layer) {
                const double x = static_cast<double>(at.x - track.a.x), y = static_cast<double>(at.y - track.a.y), t = (x * dx + y * dy) / square;
                if (t <= 0 || t >= 1 || std::hypot(x - t * dx, y - t * dy) > reach) return;
                const int node = nodeAt(track.net, at, layer);
                if (node != along[0].second && node != along[1].second) along.push_back({t, node});
            };
            for (const Track& other : board.tracks) {
                if (&other == &track || other.net != track.net || other.layer != track.layer || other.teardrop) continue;
                const double reach = static_cast<double>(track.width) / 2;
                cut(other.a, reach, track.layer), cut(other.b, reach, track.layer);
            }
            for (const Copper& land : lands) {
                if (land.net == track.net && land.layer == track.layer) cut(nodes[static_cast<std::size_t>(land.node)].at, static_cast<double>(track.width) / 2, track.layer);
            }
        }
        std::sort(along.begin(), along.end());
        for (std::size_t i = 1; i < along.size(); ++i) {
            if (along[i].second == along[i - 1].second) continue;
            const double length = whole * (along[i].first - along[i - 1].first);
            edges.push_back({along[i - 1].second, along[i].second, length, length / 1e6 * per->second});
        }
    }
    // The parts in series: from each pad on one net of the chain to each on another. As fast as the tracks of the chain are.
    double bridge = 0;
    for (int net : list) if (const TuningProfile* profile = board.tuningProfileOf(net); profile && bridge <= 0) bridge = profile->bridgeDelay;
    if (bridge <= 0 && !speed.empty()) bridge = speed.begin()->second;
    std::vector<Edge> bridges;
    double across = 0;   // the widest of each part, for the sum
    for (std::size_t f = 0; f < board.footprints.size(); ++f) {
        const std::vector<Pad>& pads = board.footprints[f].pads;
        double widest = 0;
        for (std::size_t a = 0; a < pads.size(); ++a) {
            for (std::size_t b = a + 1; b < pads.size(); ++b) {
                if (pads[a].net == pads[b].net || !nets.count(pads[a].net) || !nets.count(pads[b].net)) continue;
                const Point p = padPosition(board.footprints[f], pads[a]), q = padPosition(board.footprints[f], pads[b]);
                const double apart = std::hypot(static_cast<double>(p.x - q.x), static_cast<double>(p.y - q.y));
                bridges.push_back({padNode[{static_cast<int>(f), static_cast<int>(a)}], padNode[{static_cast<int>(f), static_cast<int>(b)}], apart, apart / 1e6 * bridge});
                widest = std::max(widest, apart);
            }
        }
        across += widest;
    }

    const auto sum = [&](ChainPath::Status status) {
        path.status = status;
        path.length = across, path.delay = across / 1e6 * bridge;
        for (int net : list) path.length += netLength(board, net), path.delay += netDelay(board, net);
        return path;
    };
    const auto endOf = [&](const std::string& end) {
        const std::size_t dot = end.rfind('.');
        const int part = dot == std::string::npos ? -1 : board.findFootprint(end.substr(0, dot));
        if (part < 0) return -1;
        const std::vector<Pad>& pads = board.footprints[static_cast<std::size_t>(part)].pads;
        for (std::size_t p = 0; p < pads.size(); ++p) {
            if (pads[p].name != end.substr(dot + 1)) continue;
            if (const auto node = padNode.find({part, static_cast<int>(p)}); node != padNode.end()) return node->second;
        }
        return -1;
    };
    const int from = endOf(chain.from), to = endOf(chain.to);
    if (from < 0 || to < 0 || from == to) return sum(ChainPath::Status::NoEnds);

    edges.insert(edges.end(), bridges.begin(), bridges.end());
    // Several pieces between the same two places are one (tracks laid over each other), the shortest.
    std::map<std::pair<int, int>, Edge> single;
    for (const Edge& edge : edges) {
        const auto [there, added] = single.try_emplace({std::min(edge.a, edge.b), std::max(edge.a, edge.b)}, edge);
        if (!added && edge.length < there->second.length) there->second = edge;
    }
    edges.clear();
    std::vector<std::vector<int>> at(nodes.size());
    for (const auto& [ends, edge] : single) {
        at[static_cast<std::size_t>(edge.a)].push_back(static_cast<int>(edges.size())), at[static_cast<std::size_t>(edge.b)].push_back(static_cast<int>(edges.size()));
        edges.push_back(edge);
    }
    // From one end over all the copper: a tree leads to every place by one way only.
    std::vector<int> by(nodes.size(), -2);
    std::vector<int> open{from};
    by[static_cast<std::size_t>(from)] = -1;
    bool loop = false;
    while (!open.empty()) {
        const int node = open.back();
        open.pop_back();
        for (int e : at[static_cast<std::size_t>(node)]) {
            if (e == by[static_cast<std::size_t>(node)]) continue;
            const Edge& edge = edges[static_cast<std::size_t>(e)];
            const int next = edge.a == node ? edge.b : edge.a;
            if (by[static_cast<std::size_t>(next)] != -2) { loop = true; continue; }
            by[static_cast<std::size_t>(next)] = e, open.push_back(next);
        }
    }
    if (by[static_cast<std::size_t>(to)] == -2) return sum(ChainPath::Status::Open);
    if (loop) return sum(ChainPath::Status::Loop);
    path.status = ChainPath::Status::Through;
    std::vector<char> on(nodes.size(), 0), used(edges.size(), 0);
    on[static_cast<std::size_t>(from)] = 1;
    for (int node = to; node != from;) {
        const int e = by[static_cast<std::size_t>(node)];
        const Edge& edge = edges[static_cast<std::size_t>(e)];
        path.length += edge.length, path.delay += edge.delay;
        on[static_cast<std::size_t>(node)] = 1, used[static_cast<std::size_t>(e)] = 1;
        node = edge.a == node ? edge.b : edge.a;
    }
    for (int end : {from, to}) if (const auto die = dies.find(end); die != dies.end()) path.length += die->second.first, path.delay += die->second.second;
    // What hangs on the way: each piece that leaves it, with all behind it.
    for (std::size_t node = 0; node < nodes.size(); ++node) {
        if (!on[node]) continue;
        for (int first : at[node]) {
            if (used[static_cast<std::size_t>(first)]) continue;
            ChainPath::Stub stub;
            stub.at = nodes[node].at, stub.layer = nodes[node].layer;
            std::vector<std::pair<int, int>> behind{{static_cast<int>(node), first}};
            bool copper = false;
            while (!behind.empty()) {
                const auto [here, e] = behind.back();
                behind.pop_back();
                if (used[static_cast<std::size_t>(e)]) continue;
                used[static_cast<std::size_t>(e)] = 1;
                const Edge& edge = edges[static_cast<std::size_t>(e)];
                stub.length += edge.length, stub.delay += edge.delay;
                const int next = edge.a == here ? edge.b : edge.a;
                copper = copper || edge.length > 0;
                if (const auto die = dies.find(next); die != dies.end()) stub.length += die->second.first, stub.delay += die->second.second;
                if (stub.layer < 0) stub.layer = nodes[static_cast<std::size_t>(next)].layer;
                for (int more : at[static_cast<std::size_t>(next)]) behind.push_back({next, more});
            }
            if (copper) path.stubs.push_back(stub);   // a via that only goes on through the board is none
        }
    }
    return path;
}

std::vector<NetChain> possibleChains(const Board& board) {
    std::vector<NetChain> chains;
    std::set<int> taken;
    for (int net = 1; net < static_cast<int>(board.nets.size()); ++net) if (board.chainOf(net)) taken.insert(net);
    for (const Zone& zone : board.zones) taken.insert(zone.net);
    for (int net = 1; net < static_cast<int>(board.nets.size()); ++net) {
        if (taken.count(net)) continue;
        const std::vector<int> way = signalThrough(board, net);
        const std::set<int> inside(way.begin(), way.end());
        if (way.size() < 2 || std::any_of(way.begin(), way.end(), [&](int one) { return taken.count(one) > 0; })) continue;
        NetChain chain;
        chain.name = board.nets[static_cast<std::size_t>(net)].name;
        for (int one : way) chain.nets.push_back(board.nets[static_cast<std::size_t>(one)].name), taken.insert(one);
        // The ends: pads of parts that are not the ones in series. With more than two of them they are for the user to say.
        std::vector<std::string> ends;
        for (const Footprint& footprint : board.footprints) {
            const auto held = [&](const Pad& pad) { return inside.count(pad.net) > 0; };
            if (footprint.pads.size() == 2 && held(footprint.pads[0]) && held(footprint.pads[1]) && footprint.pads[0].net != footprint.pads[1].net) continue;
            for (const Pad& pad : footprint.pads) if (held(pad)) ends.push_back(footprint.reference + "." + pad.name);
        }
        if (ends.size() == 2) chain.from = ends[0], chain.to = ends[1];
        chains.push_back(std::move(chain));
    }
    return chains;
}

std::vector<std::vector<int>> lengthGroupSignals(const Board& board, const Board::LengthGroup& group) {
    std::vector<std::vector<int>> ways;
    std::set<int> taken;
    // Those written out first, so that a pattern beside them does not take one of their nets.
    for (const std::string& pattern : group.nets) {
        if (pattern.find('>') == std::string::npos) continue;
        std::vector<int> way;
        std::size_t from = 0;
        while (from <= pattern.size()) {
            const std::size_t to = std::min(pattern.find('>', from), pattern.size());
            const int net = board.findNet(pattern.substr(from, to - from));
            if (net > 0 && taken.insert(net).second) way.push_back(net);
            from = to + 1;
        }
        if (!way.empty()) ways.push_back(way);
    }
    for (std::size_t net = 1; net < board.nets.size(); ++net) {
        if (taken.count(static_cast<int>(net))) continue;
        for (const std::string& pattern : group.nets) {
            if (pattern.find('>') != std::string::npos || !matchesPattern(board.nets[net].name, pattern)) continue;
            std::vector<int> way{static_cast<int>(net)};
            taken.insert(static_cast<int>(net));
            if (group.throughParts) {
                for (int next : signalThrough(board, static_cast<int>(net))) if (taken.insert(next).second) way.push_back(next);
            }
            ways.push_back(way);
            break;
        }
    }
    return ways;
}

std::vector<int> lengthGroupNets(const Board& board, const Board::LengthGroup& group) {
    std::vector<int> nets;
    for (const std::vector<int>& way : lengthGroupSignals(board, group)) nets.insert(nets.end(), way.begin(), way.end());
    std::sort(nets.begin(), nets.end());
    return nets;
}

LengthGroupState lengthGroupState(const Board& board, const Board::LengthGroup& group) {
    LengthGroupState state;
    for (const std::vector<int>& way : lengthGroupSignals(board, group)) {
        LengthGroupState::Net signal;
        signal.net = way.front();
        signal.nets = way;
        for (int net : way) {
            signal.length += netLength(board, net);
            if (group.byDelay) signal.delay += netDelay(board, net);
        }
        if (signal.length > 0) state.nets.push_back(signal);
    }
    if (state.nets.empty()) return state;
    const auto measured = [&](const LengthGroupState::Net& net) { return group.byDelay ? net.delay : net.length; };
    state.reference = group.byDelay ? group.delayTarget : static_cast<double>(group.target);
    if (state.reference <= 0) {
        for (const LengthGroupState::Net& net : state.nets) state.reference = std::max(state.reference, measured(net));
    }
    for (LengthGroupState::Net& net : state.nets) {
        // A nanometre of rounding, or a thousandth of a picosecond.
        net.fits = std::abs(measured(net) - state.reference) <= (group.byDelay ? group.delayTolerance + 0.001 : static_cast<double>(group.tolerance) + 1.0);
        state.off += net.fits ? 0 : 1;
    }
    return state;
}

double lengthGroupTarget(const Board& board, const Board::LengthGroup& group, int net) {
    const LengthGroupState state = lengthGroupState(board, group);
    if (state.reference <= 0) return 0;
    for (const LengthGroupState::Net& signal : state.nets) {
        if (std::find(signal.nets.begin(), signal.nets.end(), net) == signal.nets.end()) continue;
        const double own = netLength(board, net);
        if (!group.byDelay) return std::max(0.0, own + state.reference - signal.length);
        // What is missing, as length on the layer most of the net runs on.
        const Track* longest = nullptr;
        for (const Track& track : board.tracks) {
            if (track.net == net && !track.teardrop && (!longest || trackLength(track) > trackLength(*longest))) longest = &track;
        }
        if (!longest) return 0;
        return std::max(0.0, own + (state.reference - signal.delay) / delayPerMm(board, longest->layer, longest->width) * 1e6);
    }
    return state.reference > 0 && !group.byDelay ? state.reference : 0;
}

namespace {

// The stretch of a track that has another beside it, along the first from its start, and how far apart the two are,
// copper to copper: two straight ones that are parallel, or two arcs round the same centre.
struct Stretch {
    double from = 0, to = 0, between = 0;
};
bool runsBeside(const Track& p, const Track& n, Stretch& stretch) {
    const double half = static_cast<double>(p.width + n.width) / 2;
    TrackArc one, other;
    const bool bent = trackArc(p, one);
    if (bent != trackArc(n, other)) return false;
    if (bent) {
        if (std::hypot(one.centreX - other.centreX, one.centreY - other.centreY) > std::max(2'000.0, 0.02 * one.radius)) return false;
        const double span = std::abs(one.sweep), width = std::abs(other.sweep);
        // The middle of the other arc seen from the middle of this one, in the direction this one runs.
        const double middle = std::remainder(other.start + other.sweep / 2 - one.start - one.sweep / 2, 2 * 3.14159265358979323846) * (one.sweep < 0 ? -1 : 1);
        stretch.from = std::max(0.0, span / 2 + middle - width / 2) * one.radius;
        stretch.to = std::min(span, span / 2 + middle + width / 2) * one.radius;
        stretch.between = std::abs(one.radius - other.radius) - half;
        return true;
    }
    const double px = static_cast<double>(p.b.x - p.a.x), py = static_cast<double>(p.b.y - p.a.y), length = std::hypot(px, py);
    const double nx = static_cast<double>(n.b.x - n.a.x), ny = static_cast<double>(n.b.y - n.a.y), span = std::hypot(nx, ny);
    if (length <= 0 || span <= 0) return false;
    const double ux = px / length, uy = py / length;
    if (std::abs(ux * ny - uy * nx) / span > 0.02) return false;  // not parallel
    const double a = static_cast<double>(n.a.x - p.a.x) * ux + static_cast<double>(n.a.y - p.a.y) * uy;
    const double b = static_cast<double>(n.b.x - p.a.x) * ux + static_cast<double>(n.b.y - p.a.y) * uy;
    stretch.from = std::max(0.0, std::min(a, b));
    stretch.to = std::min(length, std::max(a, b));
    stretch.between = std::abs(static_cast<double>(n.a.x - p.a.x) * -uy + static_cast<double>(n.a.y - p.a.y) * ux) - half;
    return true;
}

// The point so far along a track from its start.
Point pointAlong(const Track& track, double along) {
    TrackArc arc;
    if (trackArc(track, arc)) {
        const double angle = arc.start + (arc.sweep < 0 ? -1 : 1) * along / arc.radius;
        return {static_cast<Coord>(std::llround(arc.centreX + arc.radius * std::cos(angle))), static_cast<Coord>(std::llround(arc.centreY + arc.radius * std::sin(angle)))};
    }
    const double x = static_cast<double>(track.b.x - track.a.x), y = static_cast<double>(track.b.y - track.a.y), length = std::hypot(x, y);
    return {track.a.x + static_cast<Coord>(std::llround(x / length * along)), track.a.y + static_cast<Coord>(std::llround(y / length * along))};
}

}  // namespace

DiffPairCoupling diffPairCoupling(const Board& board, const DiffPair& pair, Coord gap) {
    DiffPairCoupling result;
    if (gap <= 0) return result;
    const double wanted = static_cast<double>(gap), allowed = std::max(10'000.0, wanted / 10), reach = 3 * wanted;
    double furthest = 0;
    // The piece of a track that leaves a pad is not held to the gap: there the two come out of pads
    // that stand as far apart as the part has them, before they close up to the pair.
    std::vector<Shape> pads;
    for (const Footprint& part : board.footprints) {
        for (const Pad& pad : part.pads) {
            if (pad.net == pair.positive || pad.net == pair.negative) pads.push_back(padShape(part, pad));
        }
    }
    const auto leavesPad = [&](const Track& track) {
        for (const Shape& pad : pads) {
            if (distance(toVec(track.a), pad) <= 0 || distance(toVec(track.b), pad) <= 0) return true;
        }
        return false;
    };
    for (const Track& p : board.tracks) {
        if (p.net != pair.positive || p.teardrop || leavesPad(p)) continue;
        if (p.a == p.b) continue;
        for (const Track& n : board.tracks) {
            if (n.net != pair.negative || n.teardrop || n.layer != p.layer || leavesPad(n)) continue;
            Stretch stretch;
            if (!runsBeside(p, n, stretch)) continue;
            const auto [from, to, between] = stretch;
            if (to - from < 1'000) continue;
            if (between > reach) continue;  // they only pass each other at a distance
            result.coupled += to - from;
            if (std::abs(between - wanted) > allowed) {
                result.off += to - from;
                if (std::abs(between - wanted) > furthest) {
                    furthest = std::abs(between - wanted);
                    result.worst = between;
                    result.at = pointAlong(p, (from + to) / 2);
                }
            }
        }
    }
    return result;
}

DiffPairUncoupled diffPairUncoupled(const Board& board, const DiffPair& pair, Coord reach) {
    DiffPairUncoupled result;
    double longest = 0;
    for (const auto& [one, other] : {std::pair{pair.positive, pair.negative}, std::pair{pair.negative, pair.positive}}) {
        double apart = 0;
        for (const Track& p : board.tracks) {
            if (p.net != one || p.teardrop) continue;
            const double length = trackLength(p);
            if (length <= 0) continue;
            // The stretches of p that have the other net beside them, put together.
            std::vector<std::pair<double, double>> beside;
            for (const Track& n : board.tracks) {
                if (n.net != other || n.teardrop || n.layer != p.layer) continue;
                Stretch stretch;
                if (!runsBeside(p, n, stretch) || stretch.between > static_cast<double>(reach)) continue;
                if (stretch.to > stretch.from) beside.push_back({stretch.from, stretch.to});
            }
            std::sort(beside.begin(), beside.end());
            // The gaps between them are apart.
            double reached = 0;
            const auto gapUpTo = [&](double until) {
                if (until - reached > 1'000) {
                    apart += until - reached;
                    if (until - reached > longest) {
                        longest = until - reached;
                        result.at = pointAlong(p, (reached + until) / 2);
                    }
                }
            };
            for (const auto& [from, to] : beside) {
                if (from > reached) gapUpTo(from);
                reached = std::max(reached, to);
            }
            gapUpTo(length);
        }
        result.length = std::max(result.length, apart);
    }
    return result;
}

PairPaths offsetPair(const std::vector<Point>& centre, Coord distance) {
    // The corners of the line: no point twice, none in the middle of a straight run.
    std::vector<Point> line;
    for (const Point& point : centre) {
        if (!line.empty() && line.back() == point) continue;
        if (line.size() >= 2) {
            const Point& a = line[line.size() - 2];
            const Point& b = line.back();
            const double cross = static_cast<double>(b.x - a.x) * static_cast<double>(point.y - b.y) - static_cast<double>(b.y - a.y) * static_cast<double>(point.x - b.x);
            const double dot = static_cast<double>(b.x - a.x) * static_cast<double>(point.x - b.x) + static_cast<double>(b.y - a.y) * static_cast<double>(point.y - b.y);
            if (cross == 0 && dot > 0) {
                line.back() = point;
                continue;
            }
            if (cross == 0) throw std::invalid_argument("the line turns back on itself");
        }
        line.push_back(point);
    }
    if (line.size() < 2) throw std::invalid_argument("the line needs two different points at least");
    if (distance <= 0) throw std::invalid_argument("the two tracks need a distance between them");

    struct Unit { double x, y; };
    std::vector<Unit> along;
    for (std::size_t i = 1; i < line.size(); ++i) {
        const double dx = static_cast<double>(line[i].x - line[i - 1].x), dy = static_cast<double>(line[i].y - line[i - 1].y);
        const double length = std::hypot(dx, dy);
        along.push_back({dx / length, dy / length});
    }
    const double d = static_cast<double>(distance);
    const auto side = [&](double sign) {
        std::vector<Point> path;
        for (std::size_t i = 0; i < line.size(); ++i) {
            double ox, oy;
            if (i == 0 || i == line.size() - 1) {
                const Unit& u = along[i == 0 ? 0 : along.size() - 1];
                ox = -u.y * d * sign;   // straight to the side at the two ends
                oy = u.x * d * sign;
            } else {
                // Where the two lines beside the pieces before and after the corner meet.
                const Unit& u = along[i - 1];
                const Unit& v = along[i];
                const double cosine = u.x * v.x + u.y * v.y;
                if (cosine < -0.9) throw std::invalid_argument("a corner of the line is too sharp for two tracks to stay side by side");
                const double nx = -(u.y + v.y), ny = u.x + v.x;   // the normal of the bisector, not yet of unit length
                const double scale = d * sign / (1 + cosine);
                ox = nx * scale;
                oy = ny * scale;
            }
            path.push_back({line[i].x + static_cast<Coord>(std::llround(ox)), line[i].y + static_cast<Coord>(std::llround(oy))});
        }
        // On the inside of a corner a short piece would have to run backwards.
        for (std::size_t i = 1; i < path.size(); ++i) {
            const double dx = static_cast<double>(path[i].x - path[i - 1].x), dy = static_cast<double>(path[i].y - path[i - 1].y);
            if (dx * along[i - 1].x + dy * along[i - 1].y <= 0) throw std::invalid_argument("a piece of the line is too short for the inner track to get round its corners");
        }
        return path;
    };
    PairPaths paths;
    paths.left = side(1);
    paths.right = side(-1);
    return paths;
}

int routePairAlong(Board& board, const DiffPair& pair, const std::vector<Point>& centre, int layer, Coord gap, Coord width, bool positiveLeft) {
    if (gap <= 0 || width <= 0) throw std::invalid_argument("the gap and the width of the tracks must be more than nothing");
    if (layer < 0 || layer >= board.copperLayers) throw std::invalid_argument("there is no such copper layer");
    const PairPaths paths = offsetPair(centre, (gap + width) / 2);
    int added = 0;
    const auto lay = [&](int net, const std::vector<Point>& path) {
        for (std::size_t i = 1; i < path.size(); ++i) {
            board.tracks.push_back({net, layer, path[i - 1], path[i], width});
            ++added;
        }
    };
    lay(pair.positive, positiveLeft ? paths.left : paths.right);
    lay(pair.negative, positiveLeft ? paths.right : paths.left);
    return added;
}

}  // namespace ctrleda::core
