// Boards of CADSTAR from their archive.
#include "ctrleda/io/Cadstar.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <set>

#include "CadstarFile.h"
#include "Rings.h"
#include "TextBoard.h"

namespace ctrleda::io {

using namespace core;
using namespace cadstar;

namespace {

constexpr double kPi = 3.14159265358979323846;

bool isPadShape(const std::string& name) {
    static const std::set<std::string> known = {"ANNULUS", "BULLET", "ROUND", "DIAMOND", "FINGER", "OCTAGON", "RECTANGLE", "ROUNDED", "SQUARE"};
    return known.count(name) != 0;
}
const Node* padShapeIn(const Node& code) {
    for (const Node& one : code.inside) if (isPadShape(one.name)) return &one;
    return nullptr;
}
Point turned(Point p, double degrees) {
    Placed made;
    made.turn = degrees;
    return made(p);
}

class Maker {
public:
    Maker(const Node& top, TextBoard& to) : m_top(top), m_to(to), m_board(to.board) {}

    void make() {
        m_layout = m_top.child("LAYOUT");
        if (!m_layout) throw std::runtime_error("This archive of CADSTAR holds a library, not a board");
        m_parts.read(m_top);
        m_symbols = byName(m_top.child("LIBRARY"), "SYMDEF");
        codes();
        layers();
        rules();
        nets();
        for (const Node& one : m_layout->inside) if (one.name == "BOARD") outline(one);
        for (const Node& one : m_layout->inside) if (one.name == "COMP") component(one);
        for (const Node& one : m_layout->inside) if (one.name == "NET") copper(one);
        pours();
        for (const Node& one : m_layout->inside) {
            if (one.name == "COPPER") filled(one);
            else if (one.name == "AREA") area(one, one.word(4), {}, nullptr);
            else if (one.name == "FIGURE") figure(one, one.word(2), nullptr, {});
            else if (one.name == "TEXT") text(one, one.word(3), {});
            else if (one.name == "DOCSYMBOL") documentation(one);
            else if (one.name == "LINEARDIM" || one.name == "LEADERDIM" || one.name == "ANGLEDIM") dimension(one);
            else if (one.name == "DRILLTABLE") m_to.note("The table of drills was left out: ctrlEDA makes its own.");
        }
        if (std::any_of(m_board.zones.begin(), m_board.zones.end(), [](const Zone& zone) { return zone.net == 0; }) || std::any_of(m_board.tracks.begin(), m_board.tracks.end(), [](const Track& track) { return track.net == 0 && !track.drawing; })) m_to.adopt();
    }

private:
    struct Layer {
        std::vector<int> copper;
        std::optional<std::pair<DrawLayer, bool>> drawn;   // the layer of drawings, and whether it is the back one
    };
    const Node& m_top;
    TextBoard& m_to;
    Board& m_board;
    const Node* m_layout = nullptr;
    Parts m_parts;
    std::map<std::string, const Node*> m_symbols, m_lines, m_texts, m_pads, m_vias, m_pairs, m_coppers, m_routes, m_hatches, m_spacing;
    std::map<std::string, Layer> m_layers;
    std::map<int, int> m_physical;   // the number of a layer in the file -> the copper layer
    std::vector<std::pair<std::string, int>> m_planes;   // name of the net, layer
    std::map<std::string, int> m_nets;
    struct Placement {
        std::size_t footprint = 0;
        std::map<int, std::vector<std::size_t>> pads;   // by the number of the pad in the symbol
    };
    std::map<std::string, Placement> m_components;

    // ---- codes, layers, rules ----

    void codes() {
        const Node* assigned = m_top.child("ASSIGNMENTS");
        const Node* codes = assigned ? assigned->child("CODEDEFS") : nullptr;
        m_lines = byName(codes, "LINECODE"), m_texts = byName(codes, "TEXTCODE"), m_pads = byName(codes, "PADCODE"), m_vias = byName(codes, "VIACODE");
        m_pairs = byName(codes, "LAYERPAIR"), m_coppers = byName(codes, "COPPERCODE"), m_routes = byName(codes, "ROUTECODE"), m_hatches = byName(codes, "HATCHCODE");
        m_spacing = byName(codes, "SPACINGCODE");
    }
    static Coord lengthIn(const std::map<std::string, const Node*>& codes, const std::string& id, std::size_t at, Coord otherwise) {
        const auto found = codes.find(id);
        return found == codes.end() ? otherwise : found->second->length(at, otherwise);
    }
    Coord lineWidth(const std::string& id) const { return std::max(lengthIn(m_lines, id, 2, fromMm(0.12)), fromMm(0.01)); }
    Coord copperWidth(const std::string& id) const { return lengthIn(m_coppers, id, 2, fromMm(0.2)); }
    Coord routeWidth(const std::string& id) const {
        const auto found = m_routes.find(id);
        if (found == m_routes.end()) return 0;
        const Coord own = found->second->lengthOf("SROUTEWIDTH");
        return own > 0 ? own : found->second->length(2);
    }

    void layers() {
        const Node* assigned = m_top.child("ASSIGNMENTS");
        const Node* defs = assigned ? assigned->child("LAYERDEFS") : nullptr;
        if (!defs) throw std::runtime_error("The archive of CADSTAR cannot be read: the file is damaged");
        std::vector<std::pair<int, const Node*>> copper;
        for (const Node& one : defs->inside) {
            if (one.name != "LAYER") continue;
            for (const char* kind : {"ELEC", "POWER"}) if (const Node* it = one.child(kind)) copper.push_back({static_cast<int>(it->number()), &one});
        }
        std::stable_sort(copper.begin(), copper.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        if (copper.size() > 32) throw std::runtime_error("The archive of CADSTAR cannot be read: the file is damaged");
        m_board.copperLayers = std::max(static_cast<int>(copper.size()), 2);
        const int last = m_board.copperLayers - 1;
        for (std::size_t i = 0; i < copper.size(); ++i) {
            const Node& one = *copper[i].second;
            const int index = i + 1 == copper.size() && copper.size() > 1 ? last : static_cast<int>(i);
            m_physical[copper[i].first] = index;
            m_layers[one.word()].copper = {index};
            if (one.has("POWER")) m_planes.push_back({one.word(1), index});
        }
        if (const Node* technology = assigned->child("TECHNOLOGY")) if (const Node* most = technology->child("MAXPHYSLAYER")) m_physical.emplace(static_cast<int>(most->number()), last);
        const int bottom = copper.empty() ? 1 : copper.back().first;
        for (const Node& one : defs->inside) {
            if (one.name != "LAYER" || m_layers.count(one.word())) continue;
            Layer made;
            const bool all = one.has("ALLLAYER");
            if (all || one.has("ALLELEC")) for (int i = 0; i <= last; ++i) made.copper.push_back(i);
            if (one.has("ASSCOMPCOPP")) made.copper = {0};
            if (all || one.has("ALLDOC") || one.has("DOC")) made.drawn = {DrawLayer::Drawings, false};
            if (const Node* side = one.child("NONELEC")) {
                std::string name = one.word(1);
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto says = [&](std::initializer_list<const char*> any) { return std::any_of(any.begin(), any.end(), [&](const char* one) { return name.find(one) != std::string::npos; }); };
                const std::string kind = one.of("LASUBTYP");
                const auto is = [&](const char* what, std::initializer_list<const char*> any) { return kind.empty() || kind == "LAYERSUBTYPE_NONE" ? says(any) : kind == std::string("LAYERSUBTYPE_") + what; };
                const int at = static_cast<int>(side->number());
                made.drawn = {is("-", {"glue", "adhesive"}) ? DrawLayer::Adhesive : is("SILKSCREEN", {"silk", "legend"}) ? DrawLayer::Silkscreen : is("ASSEMBLY", {"assembly", "fabrication"}) ? DrawLayer::Fabrication
                              : is("SOLDERRESIST", {"resist", "mask"}) ? DrawLayer::Mask : is("PASTE", {"paste"}) ? DrawLayer::Paste : is("PLACEMENT", {"placement", "courtyard"}) ? DrawLayer::Courtyard : DrawLayer::Comments,
                              at > 1 && at >= bottom};
            }
            m_layers[one.word()] = std::move(made);
        }
    }
    const Layer& layerOf(const std::string& id) const {
        static const Layer none;
        const auto found = m_layers.find(id);
        return found == m_layers.end() ? none : found->second;
    }

    void rules() {
        Rules& r = m_board.rules;
        const auto sane = [](Coord value) { return value >= fromMm(0.03) && value <= fromMm(20); };
        if (const Coord gap = lengthIn(m_spacing, "T_T", 1, 0); sane(gap)) r.clearance = gap;
        if (const Coord edge = lengthIn(m_spacing, "C_B", 1, 0); sane(edge)) r.edgeClearance = edge;
        if (const Coord holes = lengthIn(m_spacing, "H_H", 1, 0); sane(holes)) r.holeToHole = holes;
        const Node* usual = m_top.child("DEFAULTS");
        m_usualRoute = usual ? usual->of("CONNDFLTS") : std::string();
        if (sane(routeWidth(m_usualRoute))) r.trackWidth = routeWidth(m_usualRoute);
    }
    std::string m_usualRoute;

    void nets() {
        std::set<std::string> taken;
        std::map<std::string, NetClass> classes;
        for (const Node& one : m_layout->inside) {
            if (one.name != "NET") continue;
            std::string name = one.of("SIGNAME");
            if (name.empty()) name = "$" + (one.has("SIGNUM") ? one.of("SIGNUM") : one.word());
            while (!taken.insert(name).second) name += "'";
            m_nets[one.word()] = m_board.addNet(name);
            const std::string code = one.of("NETCODE");
            const Coord width = routeWidth(code);
            if (code.empty() || code == m_usualRoute || width < fromMm(0.03) || width == m_board.rules.trackWidth) continue;
            NetClass& made = classes[code];
            made.name = m_routes.at(code)->word(1).empty() ? code : m_routes.at(code)->word(1), made.trackWidth = width;
            made.patterns.push_back(name);
        }
        for (auto& [code, one] : classes) m_board.rules.classes.push_back(std::move(one));
    }
    int netOf(const std::string& id) const {
        const auto found = m_nets.find(id);
        return found == m_nets.end() ? 0 : found->second;
    }

    void outline(const Node& from) {
        const Node* shape = shapeIn(from);
        if (!shape) return;
        const std::vector<Point> run = runOf(piecesOf(*shape));
        if (run.size() >= 4 && run.front() == run.back()) m_to.closed.push_back(ringOf(*shape));
        else m_to.edge(run);
        for (std::vector<Point>& ring : cutoutsOf(*shape)) m_to.closed.push_back(std::move(ring));
    }

    // ---- pads ----

    // A shape of copper round (0, 0) of the pad; how far it stands to the right of its place comes with it.
    static bool shaped(const Node& from, Pad& pad, Coord& aside) {
        const Coord size = from.length();
        aside = 0;
        if (size <= 0) return false;
        pad.width = pad.height = size, pad.outline.clear();
        const bool longer = from.name == "RECTANGLE" || from.name == "FINGER" || from.name == "BULLET" || from.name == "ROUNDED";
        if (longer) {
            const Coord left = from.length(1), right = from.length(2);
            pad.width = size + left + right, aside = (right - left) / 2;
        }
        if (pad.width <= 0) return false;
        const Coord w = pad.width / 2, h = pad.height / 2;
        if (from.name == "RECTANGLE" || from.name == "SQUARE") {
            pad.shape = PadShape::Rect;
        } else if (from.name == "ROUNDED") {
            pad.shape = PadShape::RoundRect, pad.cornerRatio = std::clamp(static_cast<double>(from.length(3)) / static_cast<double>(std::min(pad.width, pad.height)), 0.0, 0.5);
        } else if (from.name == "FINGER") {
            pad.shape = pad.width == pad.height ? PadShape::Circle : PadShape::Oval;
        } else if (from.name == "BULLET") {   // square on the left, round on the right
            pad.shape = PadShape::Polygon, pad.outline = {{w - h, h}, {-w, h}, {-w, -h}, {w - h, -h}};
            for (int i = 1; i < 16; ++i) pad.outline.push_back({w - h + static_cast<Coord>(std::llround(static_cast<double>(h) * std::sin(kPi * i / 16))), -static_cast<Coord>(std::llround(static_cast<double>(h) * std::cos(kPi * i / 16)))});
        } else if (from.name == "DIAMOND") {   // a square on its corner
            const Coord r = static_cast<Coord>(std::llround(static_cast<double>(size) / std::sqrt(2.0)));
            pad.shape = PadShape::Polygon, pad.outline = {{r, 0}, {0, r}, {-r, 0}, {0, -r}}, pad.width = pad.height = 2 * r;
        } else if (from.name == "OCTAGON") {
            const Coord c = static_cast<Coord>(std::llround(static_cast<double>(h) * std::tan(kPi / 8)));
            pad.shape = PadShape::Polygon, pad.outline = {{h, c}, {c, h}, {-c, h}, {-h, c}, {-h, -c}, {-c, -h}, {c, -h}, {h, -c}};
        } else {
            pad.shape = PadShape::Circle;
        }
        return true;
    }
    static std::vector<Point> cornersOf(const Pad& pad) {
        const Coord w = pad.width / 2, h = pad.height / 2;
        if (pad.shape == PadShape::Polygon) return pad.outline;
        if (pad.shape == PadShape::Rect) return {{-w, -h}, {w, -h}, {w, h}, {-w, h}};
        const Coord r = pad.shape == PadShape::RoundRect ? static_cast<Coord>(pad.cornerRatio * static_cast<double>(std::min(pad.width, pad.height))) : std::min(w, h);
        std::vector<Point> ring;
        for (int i = 0; i < 32; ++i) {
            const double t = 2 * kPi * (i + 0.5) / 32, c = std::cos(t), s = std::sin(t);
            ring.push_back({static_cast<Coord>(std::llround((c > 0 ? 1 : -1) * static_cast<double>(w - r) + c * static_cast<double>(r))), static_cast<Coord>(std::llround((s > 0 ? 1 : -1) * static_cast<double>(h - r) + s * static_cast<double>(r)))});
        }
        return ring;
    }
    static void asPolygon(Pad& pad, std::vector<Point> corners) {
        Point low = corners.at(0), high = low;
        for (Point p : corners) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
        pad.shape = PadShape::Polygon, pad.outline = std::move(corners), pad.width = high.x - low.x, pad.height = high.y - low.y;
    }

    // `side`: "TOP", "BOTTOM" or "THRU".
    std::optional<Pad> padFrom(const Node& code, const std::string& side, Point at, double orient) {
        const Node* base = padShapeIn(code);
        if (!base) return std::nullopt;
        const bool through = side != "TOP" && side != "BOTTOM";
        const int last = m_board.copperLayers - 1, own = side == "BOTTOM" ? last : 0;
        // What the layers have in place of it.
        std::map<int, const Node*> copper;
        std::map<std::pair<DrawLayer, bool>, const Node*> openings;
        for (const Node& one : code.inside) {
            const Node* shape = one.name == "PADREASSIGN" ? padShapeIn(one) : nullptr;
            if (!shape) continue;
            const Layer& layer = layerOf(one.word());
            for (int index : layer.copper) copper[index] = shape;
            if (layer.drawn) openings[*layer.drawn] = shape;
        }
        const auto on = [&](int layer) { const auto found = copper.find(layer); return found == copper.end() ? base : found->second; };
        const Node* drill = code.child("DRILL");
        const Coord hole = drill ? drill->length() : 0;
        const bool plated = !drill || !(drill->has("NONPLATED") || code.has("NONPLATED"));
        const auto within = [&](const char* name) -> Coord { return drill && drill->has(name) ? drill->lengthOf(name) : code.lengthOf(name); };
        const Node* use = on(own);
        if (through && use->length() <= 0) use = on(last)->length() > 0 ? on(last) : base;
        Pad pad;
        Coord aside = 0;
        const bool any = shaped(*use, pad, aside);
        if (!any && hole <= 0) return std::nullopt;
        pad.rotation = std::fmod(orient + use->angle(), 360), pad.offset = at;
        if (hole <= 0) {
            if (through) m_to.note("Pads on all layers without a hole came over on the front.");
            const Point shift = turned({aside, 0}, pad.rotation);
            pad.type = PadType::Smd, pad.offset = {at.x + shift.x, at.y + shift.y}, pad.opposite = side == "BOTTOM";
        } else {
            const Coord slot = within("DRILLLENGTH");
            const Node* turn = drill->child("DRILLORIENTATION") ? drill->child("DRILLORIENTATION") : code.child("DRILLORIENTATION");
            double way = turn ? std::fmod(turn->number() / 1000 + 360'000, 180) : 0;
            const Point off{within("DRILLXOFFSET"), within("DRILLYOFFSET")};
            const Point shift = turned({aside + off.x, off.y}, pad.rotation);
            pad.offset = {at.x + shift.x, at.y + shift.y};
            pad.drill = hole + std::max<Coord>(slot, 0), pad.drillHeight = slot > 0 ? hole : 0;
            if (std::abs(way - 90) < 0.01 && slot > 0) std::swap(pad.drill, pad.drillHeight), way = 0;
            if (any && (off.x != 0 || off.y != 0 || (slot > 0 && way > 0.01 && way < 179.99))) {
                // The copper round the hole, which stands beside its middle or is turned.
                std::vector<Point> corners = cornersOf(pad);
                for (Point& p : corners) p = turned({p.x - off.x, p.y - off.y}, -way);
                asPolygon(pad, std::move(corners));
                pad.rotation = std::fmod(pad.rotation + way, 360);
            }
            const Coord wide = pad.drill, high = pad.drillHeight > 0 ? pad.drillHeight : pad.drill;
            const bool ring = any && (pad.width > wide || pad.height > high || pad.shape == PadShape::Polygon);
            pad.type = plated || (ring && side != "NONE") ? PadType::ThroughHole : PadType::Mechanical;
            if (!plated && ring) m_to.note("Pads with a hole that is not plated came over as plated ones.");
            if (pad.type == PadType::Mechanical || !ring) {
                pad.shape = wide == high ? PadShape::Circle : PadShape::Oval, pad.outline.clear(), pad.width = wide, pad.height = high;
                if (pad.type == PadType::ThroughHole) {
                    const Coord rim = std::min<Coord>(fromMm(0.05), std::min(wide, high) / 4);
                    pad.width += 2 * rim, pad.height += 2 * rim, m_board.rules.minAnnularRing = std::min(m_board.rules.minAnnularRing, rim);
                }
            }
            // Its copper on the layers where it is another one, round the same hole.
            for (int i = 1; through && any && ring && pad.type == PadType::ThroughHole && i <= last; ++i) {
                const Node* here = on(i);
                if (here->name == use->name && here->words == use->words) continue;
                Pad there;
                Coord beside = 0;
                if (!shaped(*here, there, beside)) {
                    there.width = there.height = 0;
                    if (i < last) continue;   // bare inner layers are told below
                } else {
                    // As the hole stands and is turned: `pad` has its middle in the hole and the turn of the slot in it.
                    const double turnedBy = here->angle() + orient - pad.rotation;
                    std::vector<Point> corners = cornersOf(there);
                    const bool plain = std::abs(std::remainder(turnedBy, 180)) < 0.01 && beside == 0 && off.x == 0 && off.y == 0;
                    if (!plain && !(there.shape == PadShape::Circle && beside == 0 && off.x == 0 && off.y == 0)) {
                        for (Point& p : corners) {
                            const Point own = turned({p.x + beside, p.y}, here->angle() + orient), hole = turned({aside + off.x, off.y}, orient + use->angle());
                            p = turned({own.x - hole.x, own.y - hole.y}, -pad.rotation);
                        }
                        asPolygon(there, std::move(corners));
                    }
                }
                pad.forms[i == last ? kFarForm : i] = formOf(there);
            }
            bool bareInside = last > 1;
            for (int i = 1; i < last; ++i) bareInside = bareInside && on(i)->length() <= 0;
            pad.innerWhereUsed = bareInside && pad.type == PadType::ThroughHole;
        }
        if (pad.type == PadType::Mechanical) return pad;
        const auto margin = [&](DrawLayer layer) -> std::optional<Coord> {   // of an opening; none where there is no opening
            const auto found = openings.find({layer, own == last});
            const Node* opening = found == openings.end() ? base : found->second;
            if (opening->length() <= 0) return std::nullopt;
            return (opening->length() - use->length()) / 2;
        };
        pad.maskExpansion = margin(DrawLayer::Mask).value_or(-std::max(pad.width, pad.height));
        if (pad.type == PadType::Smd) {
            if (const std::optional<Coord> open = margin(DrawLayer::Paste)) { if (*open != 0) pad.pasteShrink = -*open; }
            else pad.noPaste = true;
        }
        return pad;
    }

    // ---- parts ----

    void component(const Node& from) {
        if (const Node* variant = from.child("VCOMPMASTER"); variant && !variant->word(1).empty() && variant->word() != from.word()) {
            m_to.note("Variants were left out: the board is that of the main one.");
            return;
        }
        const auto known = m_symbols.find(from.word(3));
        if (known == m_symbols.end()) {
            m_to.note("A part without its drawing in the library was left out: " + from.word(1));
            return;
        }
        const Node& symbol = *known->second;
        const Point origin = symbol.place();
        Footprint part;
        part.reference = from.word(1), part.name = joinedName(symbol.word(1), symbol.word(2));
        part.position = from.place(), part.rotation = from.angle(), part.side = from.has("MIRROR") ? Side::Back : Side::Front;
        part.locked = from.has("FIX");
        part.fields = ownFields(m_parts.fields(from.word(2), &from), part.value);
        const std::string kind = m_parts.nameOf(from.word(2));
        if (part.value.empty()) part.value = kind;
        else if (!kind.empty()) part.fields.emplace("part", kind);
        const auto here = [&](Point p) { return Point{p.x - origin.x, p.y - origin.y}; };

        // The pins of the part give the pads their names, by the identifier both carry.
        std::map<std::string, std::string> names;
        std::map<int, std::string> byNumber;
        std::size_t pins = 0, pads = 0;
        if (const Node* definition = m_parts.definition(from.word(2))) {
            for (const Node& pin : definition->inside) {
                if (pin.name != "PARTDEFINITIONPIN") continue;
                ++pins, byNumber[static_cast<int>(pin.number())] = Parts::numberOf(pin);
                if (!pin.of("PINIDENTIFIER").empty()) names[pin.of("PINIDENTIFIER")] = Parts::numberOf(pin);
            }
        }
        for (const Node& one : symbol.inside) if (one.name == "PAD") ++pads;

        Placement placement;
        placement.footprint = m_board.footprints.size();
        std::map<int, std::string> padNames;
        std::string upper = symbol.word(1);
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const bool star = upper.rfind("STARPOINTNF", 0) == 0, jumper = upper.rfind("JUMPERNF", 0) == 0;
        for (const Node& one : symbol.inside) {
            if (one.name != "PAD") continue;
            const int number = static_cast<int>(one.number());
            std::string code = one.word(1), side = one.word(2);
            double orient = one.angle();
            for (const Node& other : from.inside) {
                if (other.name != "PADEXCEPTION" || static_cast<int>(other.number()) != number) continue;
                if (other.has("PADCODEREF")) code = other.of("PADCODEREF");
                if (other.has("SIDE")) side = other.of("SIDE");
                if (other.has("ORIENT")) orient = other.angle();
            }
            const std::string identifier = one.has("PADIDENTIFIER") ? one.of("PADIDENTIFIER") : one.word();
            std::string name = identifier;
            if (const auto found = names.find(identifier); found != names.end()) name = found->second;
            else if (pins == pads && byNumber.count(number)) name = byNumber[number];
            if (one.has("PCBONLYPAD")) name.clear();
            padNames[number] = name;
            const auto stack = m_pads.find(code);
            if (stack == m_pads.end()) continue;
            std::optional<Pad> pad = padFrom(*stack->second, side, here(one.place()), orient);
            if (!pad) continue;
            pad->name = name;
            if (star && !placement.pads.empty() && pad->type == PadType::ThroughHole) pad->type = PadType::Smd, pad->drill = pad->drillHeight = 0, pad->innerWhereUsed = false;
            placement.pads[number].push_back(part.pads.size());
            part.pads.push_back(std::move(*pad));
        }
        for (const Node& one : symbol.inside) if (one.name == "COMPCOPPER") partCopper(one, part, placement, padNames, here);
        if (star || jumper) {
            std::vector<std::string> together;
            for (const auto& [number, name] : padNames) if (!name.empty()) together.push_back(name);
            if (together.size() > 1) (star ? part.netTies : part.jumpers).push_back(together);
        }

        const Placed local{origin, {}, 1, 0, false};
        for (const Node& one : symbol.inside) {
            if (one.name == "FIGURE") figure(one, one.word(2), &part, local);
            else if (one.name == "TEXT") { if (auto made = textFrom(one, one.word(3), withoutFields(one.word(1)))) made->a = here(made->a), part.graphics.push_back(*made); }
            else if (one.name == "COMPAREA") area(one, one.word(3), here, &part);
        }
        // The reference: where it stands on the board, else where the library puts it.
        bool named = false;
        for (const Node* list : {&from, &symbol}) {
            for (const Node& one : list->inside) {
                if (one.name != "TEXTLOC" || one.word() != "COMP_NAME" || named) continue;
                auto made = textFrom(one, one.word(2), "${REFERENCE}");
                if (!made) continue;
                if (list == &symbol) {
                    made->a = here(made->a);
                } else {
                    const Point inside = turned({made->a.x - part.position.x, made->a.y - part.position.y}, -part.rotation);
                    const bool back = part.side == Side::Back;
                    made->a = back ? Point{-inside.x, inside.y} : inside;
                    made->back = made->back != back;
                    // A text always reads the right way up here: one written upside down is put where it was, from its other end.
                    if (made->rotation > 90 && made->rotation <= 270) made->align = -made->align, made->valign = -made->valign;
                    made->rotation = std::fmod((back ? part.rotation - made->rotation : made->rotation - part.rotation) + 720, 360);
                }
                part.graphics.push_back(*made), named = true;
            }
        }
        m_components[from.word()] = placement;
        m_board.footprints.push_back(std::move(part));
    }

    // Copper of a part: that belonging to a pad is a pad of the same name.
    template <typename Here>
    void partCopper(const Node& from, Footprint& part, Placement& placement, const std::map<int, std::string>& names, const Here& here) {
        const Node* shape = shapeIn(from);
        const Layer& layer = layerOf(from.word(1));
        if (!shape || layer.copper.empty()) return;
        if (shape->name == "OPENSHAPE" || shape->name == "OUTLINE") {
            m_to.note("Lines of copper drawn in parts were left out.");
            return;
        }
        std::vector<Point> ring = withHoles(ringOf(*shape), cutoutsOf(*shape));
        if (ring.size() < 3) return;
        std::vector<int> with;
        if (const Node* pins = from.child("ASSOCPIN")) for (std::size_t i = 0; i < pins->words.size(); ++i) with.push_back(static_cast<int>(pins->number(i)));
        for (int index : layer.copper) {
            if (index != 0 && index != m_board.copperLayers - 1) continue;
            Pad pad;
            Point low = here(ring[0]), high = low;
            for (Point p : ring) p = here(p), low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
            pad.offset = {(low.x + high.x) / 2, (low.y + high.y) / 2};
            std::vector<Point> corners;
            for (Point p : ring) p = here(p), corners.push_back({p.x - pad.offset.x, p.y - pad.offset.y});
            asPolygon(pad, std::move(corners));
            pad.type = PadType::Smd, pad.opposite = index != 0, pad.noPaste = true, pad.maskExpansion = -std::max(pad.width, pad.height);
            if (!with.empty()) if (const auto name = names.find(with.front()); name != names.end()) pad.name = name->second;
            if (!with.empty()) placement.pads[with.front()].push_back(part.pads.size());
            part.pads.push_back(std::move(pad));
        }
    }

    // ---- routes ----

    void copper(const Node& from) {
        const int net = netOf(from.word());
        std::map<std::string, Coord> sizes;   // how wide the copper is a route begins at
        std::map<std::string, std::vector<std::pair<const Node*, Coord>>> meeting;   // the routes at a junction
        for (const Node& one : from.inside) {
            if (one.name == "VIA") {
                sizes[one.word()] = via(one, net);
            } else if (one.name == "PIN") {
                const auto part = m_components.find(one.word(1));
                if (part == m_components.end()) continue;
                const auto pads = part->second.pads.find(static_cast<int>(one.number(2)));
                if (pads == part->second.pads.end()) continue;
                for (std::size_t index : pads->second) m_board.footprints[part->second.footprint].pads[index].net = net;
                const Pad& pad = m_board.footprints[part->second.footprint].pads[pads->second.front()];
                sizes[one.word()] = std::min(pad.width, pad.height);
            } else if (one.name == "CONN") {
                const std::vector<Leg> legs = legsOf(one);
                if (legs.empty()) continue;
                meeting[one.word(0)].push_back({&one, legs.front().width}), meeting[one.word(1)].push_back({&one, legs.back().width});
            }
        }
        const auto sizeAt = [&](const std::string& end, const Node& route) {
            if (const auto found = sizes.find(end); found != sizes.end()) return found->second;
            if (end.rfind("J", 0) != 0) return std::numeric_limits<Coord>::max();
            Coord most = 0, own = 0;
            for (const auto& [other, width] : meeting[end]) (other == &route ? own : most) = std::max(other == &route ? own : most, width);
            return most > 0 ? most : own;
        };
        for (const Node& one : from.inside) {
            if (one.name != "CONN") continue;
            const Node* route = one.child("ROUTE");
            if (!route) continue;
            const std::vector<int>& layers = layerOf(route->word()).copper;
            if (layers.size() != 1) continue;
            lay(legsOf(one), sizeAt(one.word(0), one), sizeAt(one.word(1), one), net, layers.front(), one.has("FIX"));
        }
    }
    struct Leg {
        Piece piece;
        Coord width = 0;
        double length() const { return piece.sweep == 0 ? std::hypot(static_cast<double>(piece.b.x - piece.a.x), static_cast<double>(piece.b.y - piece.a.y)) : std::abs(piece.sweep) * kPi / 180 * radius(); }
        double radius() const { return std::hypot(static_cast<double>(piece.a.x - piece.centre.x), static_cast<double>(piece.a.y - piece.centre.y)); }
        // Taken in by `by` at its beginning or its end; nothing is left of one shorter than that.
        void shorten(Coord by, bool atStart) {
            const double all = length();
            if (all <= static_cast<double>(by)) {
                (atStart ? piece.a : piece.b) = atStart ? piece.b : piece.a, piece.sweep = 0;
                return;
            }
            const double part = static_cast<double>(by) / all;
            if (piece.sweep == 0) {
                const Point from = atStart ? piece.a : piece.b, to = atStart ? piece.b : piece.a;
                (atStart ? piece.a : piece.b) = Point{from.x + static_cast<Coord>(std::llround(part * static_cast<double>(to.x - from.x))), from.y + static_cast<Coord>(std::llround(part * static_cast<double>(to.y - from.y)))};
            } else {
                if (atStart) piece.a = TextBoard::arc(piece.a, piece.centre, piece.sweep * part).back();
                else piece.b = TextBoard::arc(piece.a, piece.centre, piece.sweep * (1 - part)).back();
                piece.sweep *= 1 - part;
            }
        }
    };
    std::vector<Leg> legsOf(const Node& conn) const {
        std::vector<Leg> legs;
        const Node* route = conn.child("ROUTE");
        if (!route) return legs;
        const Coord usual = routeWidth(conn.word(2)) > 0 ? routeWidth(conn.word(2)) : m_board.rules.trackWidth;
        Coord width = usual;
        bool first = true;
        Point last;
        for (const Node& one : route->inside) {
            if (one.name == "ROUTEWIDTH") width = one.length();
            if (one.name == "TDROPATSTART" || one.name == "TDROPATEND") m_to.note("Teardrops were left out: ctrlEDA makes its own.");
            if (!isVertex(one)) continue;
            if (first) { last = one.point(), first = false, width = usual; continue; }
            Leg leg;
            leg.piece = pieceTo(last, one), leg.width = width > 0 ? width : usual;
            last = leg.piece.b, width = usual;
            legs.push_back(leg);
        }
        return legs;
    }
    // Where a route grows wider, CADSTAR draws the wider piece shorter by half of the difference, so that its round end
    // does not come out of the narrow one, or of the pad; a piece of the lesser width joins the two.
    void lay(std::vector<Leg> legs, Coord atStart, Coord atEnd, int net, int layer, bool locked) {
        if (legs.empty()) return;
        const auto still = [](Point at, Coord width) { Leg made; made.piece.a = made.piece.b = at, made.width = width; return made; };
        if (atStart > 0 && atStart < legs.front().width) legs.insert(legs.begin(), still(legs.front().piece.a, atStart));
        if (atEnd > 0 && atEnd < legs.back().width) legs.push_back(still(legs.back().piece.b, atEnd));
        std::vector<Leg> all{legs.front()};
        for (std::size_t i = 1; i < legs.size(); ++i) {
            Leg next = legs[i];
            const Coord grows = (next.width - all.back().width) / 2;
            if (grows > 0) next.shorten(grows, true);
            else if (grows < 0) all.back().shorten(-grows, false);
            if (all.back().piece.b != next.piece.a) {
                Leg between;
                between.piece.a = all.back().piece.b, between.piece.b = next.piece.a, between.width = std::min(all.back().width, next.width);
                all.push_back(between);
            }
            all.push_back(next);
        }
        for (const Leg& one : all) track(one.piece, one.width, net, layer, false, locked);
    }
    void track(const Piece& piece, Coord width, int net, int layer, bool drawing, bool locked = false) {
        if (piece.a == piece.b || width <= 0) return;
        Track made;
        made.net = net, made.layer = layer, made.a = piece.a, made.b = piece.b, made.width = width, made.bow = piece.bow(), made.drawing = drawing, made.locked = locked;
        m_board.tracks.push_back(made);
    }

    Coord via(const Node& from, int net) {
        const auto code = m_vias.find(from.word(1));
        if (code == m_vias.end()) return std::numeric_limits<Coord>::max();
        const Node* shape = padShapeIn(*code->second);
        const int last = m_board.copperLayers - 1;
        Via made;
        made.net = net, made.position = from.place(), made.diameter = shape ? shape->length() : 0, made.drill = code->second->lengthOf("DRILL"), made.locked = from.has("FIX");
        if (shape && shape->name != "ROUND" && shape->name != "ANNULUS") m_to.note("Vias are round here: those of another shape came over with their size.");
        std::map<int, Coord> other;
        for (const Node& one : code->second->inside) if (one.name == "VIAREASSIGN") if (const Node* here = padShapeIn(one)) for (int layer : layerOf(one.word()).copper) other[layer] = here->length();
        if (const auto top = other.find(0); top != other.end() && top->second > 0) made.diameter = top->second;
        bool bare = last > 1;
        for (int i = 1; i < last; ++i) bare = bare && other.count(i) && other[i] <= 0;
        made.innerWhereUsed = bare;
        if (made.drill <= 0) made.drill = made.diameter / 2;
        if (made.diameter <= made.drill) made.diameter = made.drill + fromMm(0.1);
        if (made.drill <= 0) return 0;
        for (const auto& [layer, size] : other) if (layer > 0 && size != made.diameter && !(bare && layer < last)) made.sizes[layer == last ? kFarForm : layer] = std::max<Coord>(size, 0);
        if (const auto pair = m_pairs.find(from.word(2)); pair != m_pairs.end()) {
            const auto of = [&](std::size_t i, int otherwise) { const auto found = m_physical.find(static_cast<int>(pair->second->number(i))); return found == m_physical.end() ? otherwise : found->second; };
            const int a = of(2, 0), b = of(3, last), first = std::min(a, b), end = std::max(a, b);
            if (first < end && (first > 0 || end < last)) made.from = first, made.to = end;
        }
        m_board.vias.push_back(made);
        return made.diameter;
    }

    // ---- areas of copper ----

    void hatch(Zone& zone, const std::string& code) const {
        const auto found = m_hatches.find(code);
        const Node* lines = found == m_hatches.end() ? nullptr : found->second->child("HATCH");
        if (!lines) return;
        const Coord step = lines->length(0), width = lines->length(2) > 0 ? lines->length(2) : lines->length(1);
        if (width <= 0 || step <= width) return;
        zone.hatched = true, zone.hatchWidth = width, zone.hatchGap = step - width, zone.hatchAngle = std::fmod(lines->angle(), 90);
    }
    void keepHoles(const Node& shape, int layer) {
        for (std::vector<Point>& ring : cutoutsOf(shape)) {
            Keepout made;
            made.layer = layer, made.outline = std::move(ring), made.tracks = made.vias = false;
            m_board.keepouts.push_back(std::move(made));
        }
    }
    void pours() {
        for (const Node& one : m_layout->inside) {
            if (one.name != "TEMPLATE") continue;
            const Node *shape = shapeIn(one), *pouring = one.child("POURING");
            const std::vector<int>& layers = layerOf(one.word(4)).copper;
            const int net = netOf(one.word(3));
            if (!shape || layers.empty()) continue;
            if (net == 0) {
                m_to.note("Poured areas without a net were left out.");
                continue;
            }
            for (int layer : layers) {
                Zone zone;
                zone.net = net, zone.layer = layer, zone.name = one.word(2), zone.outline = ringOf(*shape);
                if (zone.outline.size() < 3) continue;
                zone.padConnection = PadConnection::Solid;
                if (pouring) {
                    zone.minWidth = std::clamp(copperWidth(pouring->word(0)), fromMm(0.05), fromMm(0.5));
                    const Coord more = pouring->length(4), gap = pouring->length(2), spoke = copperWidth(pouring->word(1));
                    if (more > 0) zone.clearance = m_board.rules.clearance + more;
                    if (!pouring->has("NOPINRELIEF") && gap > 0) zone.padConnection = PadConnection::Thermal, zone.thermalGap = gap, zone.spokeWidth = std::max(spoke, zone.minWidth);
                    if (pouring->has("HATCHCODEREF")) hatch(zone, pouring->of("HATCHCODEREF"));
                }
                m_board.zones.push_back(std::move(zone));
            }
            for (int layer : layers) keepHoles(*shape, layer);
        }
        // A layer that is a plane carries the net it is called after.
        for (const auto& [name, layer] : m_planes) {
            const int net = m_board.findNet(name);
            if (net <= 0) {
                m_to.note("The net of a plane was not found: " + name);
                continue;
            }
            Zone zone;
            zone.net = net, zone.layer = layer, zone.name = name, zone.padConnection = PadConnection::Thermal, zone.thermalGap = std::max(m_board.rules.clearance, fromMm(0.1));
            m_board.zones.push_back(std::move(zone));
        }
    }
    void filled(const Node& from) {
        const Node* shape = shapeIn(from);
        const Node* owner = from.child("NETREF");
        if (from.has("POURED") || !shape) return;   // it is poured again
        const int net = owner ? netOf(owner->word()) : 0;
        for (int layer : layerOf(from.word(2)).copper) {
            if (shape->name == "OPENSHAPE" || shape->name == "OUTLINE") {
                const Coord width = copperWidth(from.word(1));
                for (const Piece& piece : piecesOf(*shape)) track(piece, width, net, layer, false);
                for (const std::vector<Point>& ring : cutoutsOf(*shape)) {
                    m_to.track(net, layer, ring, width);
                    m_to.track(net, layer, {ring.back(), ring.front()}, width);
                }
                continue;
            }
            Zone zone;
            zone.net = net, zone.layer = layer, zone.solid = true, zone.keepIslands = true, zone.outline = withHoles(ringOf(*shape), cutoutsOf(*shape));
            if (zone.outline.size() < 3) continue;
            if (shape->name == "HATCHED") {
                hatch(zone, shape->word());
                if (zone.hatched) zone.solid = false, zone.priority = 1;
            }
            m_board.zones.push_back(std::move(zone));
        }
    }
    void area(const Node& from, const std::string& layerName, const std::function<Point(Point)>& here, const Footprint* part) {
        const Node *shape = shapeIn(from), *usage = from.child("USAGE");
        if (!shape || !usage) return;
        const auto uses = [&](const char* what) { return usage->has(what) || std::find(usage->words.begin(), usage->words.end(), what) != usage->words.end(); };
        const bool tracks = uses("NO_TRACKS"), vias = uses("NO_VIAS"), parts = !part && uses("KEEPOUT") && uses("PLACEMENT");
        const bool everything = !part && uses("KEEPOUT") && uses("ROUTING");
        if (!tracks && !vias && !parts && !everything) {
            m_to.note("Areas for parts or routes of their own were left out: here an area keeps things out.");
            return;
        }
        std::vector<Point> ring = ringOf(*shape);
        if (ring.size() < 3) return;
        if (part) for (Point& p : ring) p = footprintPoint(*part, here(p));
        std::vector<int> layers = layerOf(layerName).copper;
        if (layers.empty() || static_cast<int>(layers.size()) == m_board.copperLayers) layers = {-1};
        for (int layer : layers) {
            if (part && part->side == Side::Back && layer >= 0) layer = m_board.copperLayers - 1 - layer;
            Keepout made;
            made.layer = layer, made.outline = ring, made.parts = parts, made.copper = tracks || vias || everything, made.tracks = tracks || everything, made.vias = vias || everything;
            m_board.keepouts.push_back(std::move(made));
        }
    }

    // ---- drawings ----

    void figure(const Node& from, const std::string& layerName, Footprint* part, const std::optional<Placed>& placed, bool lines = true) {
        const Node* shape = shapeIn(from);
        const Layer& layer = layerOf(layerName);
        if (!shape || (layer.copper.empty() && !layer.drawn)) return;
        const Coord width = lines ? lineWidth(from.word(1)) : fromMm(0.12);
        const auto put = [&](const std::vector<Piece>& pieces, bool fill) {
            std::vector<Piece> made = pieces;
            if (placed) for (Piece& one : made) one = (*placed)(one);
            if (layer.drawn) {
                FootprintGraphic graphic;
                graphic.layer = layer.drawn->first, graphic.back = layer.drawn->second, graphic.width = width;
                const auto add = [&](const FootprintGraphic& one) { (part ? part->graphics : m_board.drawings).push_back(one); };
                if (fill) {
                    graphic.kind = FootprintGraphic::Kind::Polygon, graphic.filled = true, graphic.width = 0;
                    std::vector<Point> ring = runOf(made);
                    std::vector<std::vector<Point>> holes = cutoutsOf(*shape);
                    if (placed) for (auto& hole : holes) for (Point& p : hole) p = (*placed)(p);
                    while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
                    graphic.points = withHoles(std::move(ring), holes);
                    if (graphic.points.size() >= 3) add(graphic);
                    return;
                }
                for (const Piece& one : made) {
                    if (one.a == one.b) continue;
                    graphic.a = one.a, graphic.b = one.b, graphic.radius = one.bow(), graphic.kind = graphic.radius != 0 ? FootprintGraphic::Kind::Arc : FootprintGraphic::Kind::Line;
                    add(graphic);
                }
            } else if (!part) {
                for (int index : layer.copper) for (const Piece& one : made) track(one, width, 0, index, true);
            } else {
                m_to.note("Lines of copper drawn in parts were left out.");
            }
        };
        const bool fill = shape->name == "SOLID" || shape->name == "HATCHED";
        put(piecesOf(*shape), fill);
        if (!fill) for (const Node& one : shape->inside) if (one.name == "CUTOUT") put(piecesOf(one), false);
    }

    // A text with its place as it is written there: a TEXT, or the place of a reference.
    std::optional<FootprintGraphic> textFrom(const Node& from, const std::string& layerName, std::string words) const {
        const Layer& layer = layerOf(layerName);
        const auto code = m_texts.find(from.word(from.name == "TEXT" ? 2 : 1));
        while (!words.empty() && words.back() == '\n') words.pop_back();
        if (words.empty() || (!layer.drawn && layer.copper.empty())) return std::nullopt;
        FootprintGraphic made;
        made.kind = FootprintGraphic::Kind::Text, made.text = std::move(words), made.a = from.place(), made.rotation = from.angle();
        // The height is that of the whole line: letters take 19 parts of 24.
        const double high = code == m_texts.end() ? 1e6 : static_cast<double>(code->second->length(3)) * 19 / 24;
        if (high <= 0) return std::nullopt;
        made.size = static_cast<Coord>(std::llround(high));
        const Coord pen = code == m_texts.end() ? 0 : code->second->length(2), wide = code == m_texts.end() ? 0 : code->second->length(4);
        made.width = pen > 0 ? pen : made.size / 8;
        if (wide > 0) made.stretch = std::clamp(static_cast<double>(wide) / high, 0.3, 3.0);
        std::tie(made.align, made.valign) = alignOf(from);
        if (layer.drawn) made.layer = layer.drawn->first, made.back = layer.drawn->second;
        else made.back = layer.copper.front() == m_board.copperLayers - 1;
        made.mirrored = from.has("MIRROR") != made.back;
        return made;
    }
    void text(const Node& from, const std::string& layerName, const std::optional<Placed>& placed) {
        std::optional<FootprintGraphic> made = textFrom(from, layerName, withoutFields(from.word(1)));
        if (!made) return;
        if (placed) {
            made->a = (*placed)(made->a), made->size = static_cast<Coord>(std::llround(static_cast<double>(made->size) * placed->scale)), made->width = static_cast<Coord>(std::llround(static_cast<double>(made->width) * placed->scale));
            made->rotation = std::fmod(placed->turn + (placed->mirror ? 360 - made->rotation : made->rotation), 360);
            if (placed->mirror) made->mirrored = !made->mirrored;
        }
        if (made->rotation > 90 && made->rotation <= 270) made->align = -made->align, made->valign = -made->valign;
        const Layer& layer = layerOf(layerName);
        if (layer.drawn) {
            m_board.drawings.push_back(*made);
            return;
        }
        for (int index : layer.copper) {
            if (layer.copper.size() > 1 && index != 0 && index != m_board.copperLayers - 1) continue;
            made->back = index == m_board.copperLayers - 1, made->mirrored = from.has("MIRROR") != made->back;
            PlacedGraphic drawn;
            drawn.graphic = &*made, drawn.back = made->back, drawn.points = {made->a}, drawn.text = made->text, drawn.rotation = made->rotation;
            for (const auto& [a, b] : placedTextStrokes(drawn)) {
                Piece piece;
                piece.a = a, piece.b = b;
                track(piece, made->width, 0, index, true);
            }
        }
    }
    void documentation(const Node& from) {
        const auto symbol = m_symbols.find(from.word(1));
        if (symbol == m_symbols.end()) return;
        const Placed placed = placedAs(from, symbol->second->place());
        for (const Node& one : symbol->second->inside) {
            if (one.name == "FIGURE") figure(one, from.word(2), nullptr, placed);
            else if (one.name == "TEXT") text(one, from.word(2), placed);
        }
    }
    void dimension(const Node& from) {
        m_to.note("Dimensions came over as lines and texts.");
        std::string layerName;
        for (const std::string& word : from.words) if (word.rfind("LAY", 0) == 0 && layerName.empty()) layerName = word;
        const Layer& layer = layerOf(layerName);
        if (!layer.drawn) return;
        for (const Node& one : from.inside) {
            if (one.name == "TEXT") text(one, one.word(3), {});
            std::vector<Point> at;
            for (const Node& point : one.inside) if (point.name == "PT") at.push_back(point.point());
            if (one.name.size() < 4 || one.name.compare(one.name.size() - 4, 4, "LINE") != 0 || at.size() < 2 || at[0] == at[1]) continue;
            FootprintGraphic made;
            made.layer = layer.drawn->first, made.back = layer.drawn->second, made.width = lineWidth(one.word()), made.a = at[0], made.b = at[1];
            if (one.name == "ANGULARLINE" && at.size() > 2) {
                const auto way = [&](Point p) { return std::atan2(static_cast<double>(p.y - at[2].y), static_cast<double>(p.x - at[2].x)) * 180 / kPi; };
                Piece piece;
                piece.a = at[0], piece.b = at[1], piece.centre = at[2], piece.sweep = std::fmod(way(at[1]) - way(at[0]) + 720, 360);
                made.kind = FootprintGraphic::Kind::Arc, made.radius = piece.bow();
                if (made.radius == 0) made.kind = FootprintGraphic::Kind::Line;
            }
            m_board.drawings.push_back(made);
        }
    }
};

bool begins(const std::string& head, const char* name) {
    std::size_t at = head.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    while (at < head.size() && std::isspace(static_cast<unsigned char>(head[at]))) ++at;
    if (at >= head.size() || head[at] != '(') return false;
    ++at;
    while (at < head.size() && std::isspace(static_cast<unsigned char>(head[at]))) ++at;
    return head.compare(at, std::string(name).size(), name) == 0;
}

}  // namespace

bool isCadstarBoard(const std::string& head) { return begins(head, "CADSTARPCB"); }
bool isCadstarSchematic(const std::string& head) { return begins(head, "CADSTARSCM"); }

void importCadstarBoard(const std::string& text, Board& board, KicadProjectReport* report) {
    if (!isCadstarBoard(text)) throw std::runtime_error("This is no board of CADSTAR");
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        const Node top = archive(text, "CADSTARPCB");
        TextBoard into(made, told);
        Maker(top, into).make();
        into.limits();
        into.finish();
    });
}

}  // namespace ctrleda::io
