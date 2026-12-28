// Boards of Cadence Allegro. The file is read by AllegroFile.h; here its things become a board. Lengths are whole
// numbers of the unit of the file over its divisor, y runs up, angles are thousandths of a degree against the clock.

#include "ctrleda/io/AllegroImport.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

#include "AllegroFile.h"
#include "Rings.h"
#include "TextBoard.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/io/BoardFile.h"

namespace ctrleda::io {

using namespace core;
using allegro::File;
using allegro::Padstack;
using allegro::PadShapeOf;
using allegro::Thing;

namespace {

constexpr double kPi = 3.14159265358979323846;

// The classes of layers this reader looks at, and what is fixed within them.
enum Class { BoardGeometry = 0x01, ComponentValue = 0x02, DeviceType = 0x03, DrawingFormat = 0x04, Etch = 0x06, Manufacturing = 0x07, PackageGeometry = 0x09, PackageKeepout = 0x0B, RefDes = 0x0D, RouteKeepout = 0x0F, ViaKeepout = 0x13, AntiEtch = 0x14, Boundary = 0x15 };

struct Place { int group = 0, layer = 0; };

struct Piece {
    Point a, b, centre;
    bool arc = false;
    double sweep = 0;   // degrees against the clock
    Coord width = 0;
};

class Allegro {
public:
    Allegro(const File& file, TextBoard& into) : m_file(file), m_to(into), m_board(into.board) {
        static const double units[] = {0, 25'400, 25'400'000, 1'000'000, 10'000'000, 1'000};   // in nm
        m_scale = units[file.units] / file.divisor;
        m_fonts = file.fonts();
    }

    void read() {
        layers();
        nets();
        for (const Thing* def : m_file.chain(File::Footprints))
            if (def->kind == 0x2B) for (const Thing* part : m_file.chain(m_file.word(*def, "inst"), m_file.word(*def, "key"))) if (part->kind == 0x2D) footprint(*def, *part);
        copper();
        pours();
        drawings();
        outline();
        rules();
    }

private:
    const File& m_file;
    TextBoard& m_to;
    Board& m_board;
    double m_scale = 1;
    std::vector<File::Letters> m_fonts;
    std::vector<File::LayerName> m_copper;
    std::map<int, std::vector<File::LayerName>> m_named;     // of the other classes
    std::map<std::uint32_t, int> m_nets;                     // key -> net here
    std::map<std::uint32_t, Padstack> m_stacks;
    struct Fill { const Thing* shape; int net, layer; };
    std::map<std::uint32_t, Fill> m_fills;                   // copper shapes on the nets
    std::vector<std::vector<Point>> m_outlines[2], m_cuts;   // of the design, and of the older outline
    std::vector<std::pair<Point, Point>> m_edges[2];
    std::set<std::uint32_t> m_partTexts;
    int m_openVias = 0, m_coveredVias = 0;

    // ---- small things ----

    Coord length(double value) const {
        const double made = value * m_scale;
        if (!(std::abs(made) < 1e13)) allegro::damaged();
        return static_cast<Coord>(std::llround(made));
    }
    Point point(const Thing& thing, const char* x, const char* y) const { return {length(m_file.number(thing, x)), length(m_file.number(thing, y))}; }
    double angle(const Thing& thing) const { return std::fmod(static_cast<double>(m_file.number(thing, "rotation")) / 1000 + 720'000, 360); }
    Place place(const Thing& thing) const { return {m_file.byte(thing, 2), m_file.byte(thing, 3)}; }
    int layerOf(Place at) const {   // of copper; -1 when it is none
        return (at.group == Etch || at.group == Boundary || at.group == AntiEtch) && at.layer < static_cast<int>(m_copper.size()) ? at.layer : -1;
    }
    bool plane(int layer) const { return layer >= 0 && layer < static_cast<int>(m_copper.size()) && (m_copper[static_cast<std::size_t>(layer)].flags & 0x100) != 0; }
    std::string nameOf(Place at) const {
        const auto found = m_named.find(at.group);
        return found != m_named.end() && at.layer < static_cast<int>(found->second.size()) ? found->second[static_cast<std::size_t>(at.layer)].name : std::string();
    }

    std::vector<Piece> pieces(std::uint32_t first, std::uint32_t owner) const {
        std::vector<Piece> run;
        for (const Thing* one : m_file.chain(first, owner)) {
            Piece piece;
            if (one->kind == 0x01) {
                piece.a = point(*one, "sx", "sy"), piece.b = point(*one, "ex", "ey"), piece.arc = true;
                piece.centre = {length(m_file.real(*one, "cx")), length(m_file.real(*one, "cy"))};
                const auto turned = [&](Point p) { return std::atan2(static_cast<double>(p.y - piece.centre.y), static_cast<double>(p.x - piece.centre.x)) * 180 / kPi; };
                const bool clockwise = (m_file.byte(*one, 3) & 0x40) != 0;
                piece.sweep = piece.a == piece.b ? 360 : turned(piece.b) - turned(piece.a);
                if (piece.a != piece.b) {
                    while (piece.sweep <= 0) piece.sweep += 360;
                    if (clockwise) piece.sweep -= 360;
                    if (piece.sweep == 0) piece.sweep = clockwise ? -360 : 360;
                }
            } else if (one->kind >= 0x15 && one->kind <= 0x17) {
                piece.a = point(*one, "sx", "sy"), piece.b = point(*one, "ex", "ey");
            } else {
                continue;
            }
            piece.width = length(m_file.number(*one, "width"));
            run.push_back(piece);
        }
        return run;
    }
    static std::vector<Point> pointsOf(const Piece& piece) {
        return piece.arc ? TextBoard::arc(piece.a, piece.centre, piece.sweep, &piece.b) : std::vector<Point>{piece.a, piece.b};
    }
    static std::vector<Point> ringOf(const std::vector<Piece>& run) {
        std::vector<Point> ring;
        for (const Piece& piece : run) for (Point p : pointsOf(piece)) if (ring.empty() || ring.back() != p) ring.push_back(p);
        while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
        return ring;
    }
    std::vector<Point> rectangle(const Thing& thing) const {
        const Point a{length(m_file.number(thing, "box")), length(m_file.number(thing, "box", 1))}, c{length(m_file.number(thing, "box", 2)), length(m_file.number(thing, "box", 3))};
        std::vector<Point> ring{a, {c.x, a.y}, c, {a.x, c.y}};
        if (const double turn = angle(thing); turn != 0) for (Point& p : ring) p = turnedRound(p, a, turn);
        return ring;
    }
    static Point turnedRound(Point p, Point centre, double degrees) {
        const double t = degrees * kPi / 180, x = static_cast<double>(p.x - centre.x), y = static_cast<double>(p.y - centre.y);
        return {centre.x + static_cast<Coord>(std::llround(x * std::cos(t) - y * std::sin(t))), centre.y + static_cast<Coord>(std::llround(x * std::sin(t) + y * std::cos(t)))};
    }
    std::vector<std::vector<Point>> holesOf(const Thing& shape) const {
        std::vector<std::vector<Point>> holes;
        for (const Thing* hole : m_file.chain(m_file.word(shape, "hole"), m_file.word(shape, "key"))) {
            if (hole->kind != 0x34) break;
            if (std::vector<Point> ring = ringOf(pieces(m_file.word(*hole, "first"), m_file.word(*hole, "key"))); ring.size() >= 3) holes.push_back(std::move(ring));
        }
        return holes;
    }
    // The ring of anything that encloses an area.
    std::vector<Point> areaOf(const Thing& thing) const {
        if (thing.kind == 0x0E || thing.kind == 0x24) return rectangle(thing);
        if (thing.kind == 0x14 || thing.kind == 0x28) return ringOf(pieces(m_file.word(thing, "first"), m_file.word(thing, "key")));
        return {};
    }
    std::uint32_t shapeFlags(const Thing& shape) const { return m_file.word(shape, "flags"); }

    // ---- layers and nets ----

    void layers() {
        const std::uint32_t etch = m_file.layerMap[Etch];
        m_copper = m_file.layerList(etch);
        if (m_copper.empty()) m_copper.resize(2);
        for (int i = 0; i < 28; ++i) if (i != Etch && m_file.layerMap[i] != etch) m_named[i] = m_file.layerList(m_file.layerMap[i]);
        // Boards have an even number of copper layers here: an odd one gets an empty layer before the last.
        m_odd = m_copper.size() % 2 != 0;
        m_board.copperLayers = std::max(2, static_cast<int>(m_copper.size()) + (m_odd ? 1 : 0));
        if (m_odd && m_copper.size() > 1) m_to.note("The board has an odd number of copper layers: an empty one was added before the last.");
    }
    bool m_odd = false;
    int here(int layer) const { return m_odd && layer > 0 && layer == static_cast<int>(m_copper.size()) - 1 ? layer + 1 : layer; }

    void nets() {
        int bare = 0;
        for (const Thing* net : m_file.chain(File::Nets)) {
            if (net->kind != 0x1B) continue;
            std::string name = asUtf8(m_file.text(m_file.word(*net, "name")));
            if (name.empty()) {   // one the program made for a pin that is left open is no net
                int items = 0;
                for (const Thing* link : m_file.chain(m_file.word(*net, "assign"), m_file.word(*net, "key"))) if (link->kind == 0x04) items += static_cast<int>(m_file.chain(m_file.word(*link, "item"), m_file.word(*link, "key")).size());
                if (items < 2) continue;
                name = "Net_" + std::to_string(++bare);
            }
            const int known = m_board.findNet(name);
            m_nets[m_file.word(*net, "key")] = known > 0 ? known : m_board.addNet(name);
        }
    }
    int netOf(std::uint32_t assignment) const {
        const Thing* link = m_file.find(assignment, 0x04);
        const auto net = link ? m_nets.find(m_file.word(*link, "net")) : m_nets.end();
        return net == m_nets.end() ? 0 : net->second;
    }

    const Padstack* stack(std::uint32_t key) {
        const auto known = m_stacks.find(key);
        if (known != m_stacks.end()) return &known->second;
        const Thing* thing = m_file.find(key, 0x1C);
        return thing ? &m_stacks.emplace(key, m_file.padstack(*thing)).first->second : nullptr;
    }

    // ---- pads ----

    // A shape of a padstack as that of a pad, its middle at the shift of the shape. False when it is none.
    bool shaped(const PadShapeOf& from, Pad& pad) {
        const Coord w = std::abs(length(from.width)), h = std::abs(length(from.height)), least = std::min(w, h);
        pad.width = w, pad.height = h, pad.outline.clear();
        const auto cut = [&](Coord c) {
            pad.shape = PadShape::Polygon;
            const Coord x = w / 2, y = h / 2;
            pad.outline = {{-x + c, -y}, {x - c, -y}, {x, -y + c}, {x, y - c}, {x - c, y}, {-x + c, y}, {-x, y - c}, {-x, -y + c}};
        };
        switch (from.type) {
            case 0x02: pad.shape = PadShape::Circle, pad.height = w; break;
            case 0x05: pad.shape = PadShape::Rect, pad.height = w; break;
            case 0x06: pad.shape = PadShape::Rect; break;
            case 0x0B: case 0x0C: pad.shape = w == h ? PadShape::Circle : PadShape::Oval; break;
            case 0x1B: pad.shape = PadShape::RoundRect, pad.cornerRatio = from.radius > 0 && least > 0 ? std::clamp(static_cast<double>(length(from.radius)) / static_cast<double>(least), 0.0, 0.5) : 0.25; break;
            case 0x1C: cut(from.radius > 0 ? std::min(length(from.radius), least / 2) : least / 4); break;
            case 0x03: cut(static_cast<Coord>(std::llround(static_cast<double>(least) * (1 - 1 / std::sqrt(2.0))))); break;
            case 0x07: pad.shape = PadShape::Polygon, pad.outline = {{0, -h / 2}, {w / 2, 0}, {0, h / 2}, {-w / 2, 0}}; break;
            case 0x0F: pad.shape = PadShape::Polygon, pad.outline = {{-w / 4, -h / 2}, {w / 4, -h / 2}, {w / 2, 0}, {w / 4, h / 2}, {-w / 4, h / 2}, {-w / 2, 0}}; break;
            case 0x10: pad.shape = PadShape::Polygon, pad.outline = {{0, -h / 2}, {w / 2, -h / 4}, {w / 2, h / 4}, {0, h / 2}, {-w / 2, h / 4}, {-w / 2, -h / 4}}; break;
            case 0x12: pad.shape = PadShape::Polygon, pad.outline = {{-w / 2, -h / 2}, {w / 2, -h / 2}, {0, h / 2}}; break;
            case 0x0A: pad.shape = PadShape::Polygon, pad.outline = {{-w / 3, -h / 2}, {w / 3, -h / 2}, {w / 2, h / 6}, {0, h / 2}, {-w / 2, h / 6}}; break;
            case 0x16: {
                const Thing* shape = m_file.find(from.shape, 0x28);
                if (shape) pad.outline = ringOf(pieces(m_file.word(*shape, "first"), m_file.word(*shape, "key")));
                if (pad.outline.size() < 3) return false;
                pad.shape = PadShape::Polygon;
                boxed(pad);
                break;
            }
            default: return false;
        }
        return pad.width > 0 && pad.height > 0;
    }
    static void boxed(Pad& pad) {
        Point low = pad.outline[0], high = low;
        for (Point p : pad.outline) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
        pad.width = high.x - low.x, pad.height = high.y - low.y;
    }
    static std::vector<Point> cornersOf(const Pad& pad) {
        const Coord w = pad.width / 2, h = pad.height / 2;
        if (pad.shape == PadShape::Polygon) return pad.outline;
        if (pad.shape == PadShape::Rect || pad.shape == PadShape::RoundRect) return {{-w, -h}, {w, -h}, {w, h}, {-w, h}};
        std::vector<Point> ring;
        const Coord r = std::min(w, h);
        for (int i = 0; i < 32; ++i) {
            const double t = 2 * kPi * (i + 0.5) / 32, c = std::cos(t), s = std::sin(t);
            ring.push_back({static_cast<Coord>(std::llround((c > 0 ? 1 : -1) * static_cast<double>(w - r) + c * static_cast<double>(r))), static_cast<Coord>(std::llround((s > 0 ? 1 : -1) * static_cast<double>(h - r) + s * static_cast<double>(r)))});
        }
        return ring;
    }

    // How much larger the opening is than the pad on every side; without a value there is no opening.
    static std::optional<Coord> margin(const PadShapeOf& opening, const PadShapeOf& pad, double scale) {
        if (opening.type == 0) return std::nullopt;
        if (opening.width <= 0 || opening.height <= 0 || pad.width <= 0 || pad.height <= 0) return Coord{0};
        const double wide = std::abs(opening.width) - std::abs(pad.width), high = std::abs(opening.height) - std::abs(pad.height);
        return static_cast<Coord>(std::llround(std::min(wide, high) / 2 * scale));
    }

    // The copper of a padstack on one side as a pad there: `far` is the side away from the part.
    std::optional<Pad> padFrom(const Padstack& from, const PadShapeOf& shape, Pad pad, bool far) {
        if (!shaped(shape, pad)) {
            if (shape.type != 0) m_to.note("Pads of a shape ctrlEDA has not were left out.");
            return std::nullopt;
        }
        // Copper beside its place: with a hole it is the outline round that.
        if (const Point shift{length(shape.x), length(shape.y)}; shift.x != 0 || shift.y != 0) {
            if (pad.drill > 0) {
                std::vector<Point> corners = cornersOf(pad);
                for (Point& p : corners) p = {p.x + shift.x, p.y + shift.y};
                pad.shape = PadShape::Polygon, pad.outline = std::move(corners);
                boxed(pad);
            } else {
                const Point turned = turnedRound(shift, {}, pad.rotation);
                pad.offset = {pad.offset.x + turned.x, pad.offset.y + turned.y};
            }
        }
        if (const std::optional<Coord> open = margin(far ? from.maskBottom : from.maskTop, shape, m_scale)) {
            if (*open != m_board.rules.maskExpansion) pad.maskExpansion = *open;
        } else {
            pad.maskExpansion = -std::max(pad.width, pad.height);
        }
        if (pad.type == PadType::Smd) {
            if (const std::optional<Coord> open = margin(far ? from.pasteBottom : from.pasteTop, shape, m_scale)) { if (*open != 0) pad.pasteShrink = -*open; }
            else pad.noPaste = true;
            pad.opposite = far;
        }
        return pad;
    }

    void addPad(Footprint& part, const Thing& placed) {
        const Thing* info = m_file.find(m_file.word(placed, "pad"), 0x0D);
        const Padstack* from = info ? stack(m_file.word(*info, "stack")) : nullptr;
        if (!from) return;
        Pad pad;
        pad.name = asUtf8(m_file.text(m_file.word(*info, "name")));
        pad.offset = point(*info, "x", "y");
        pad.rotation = angle(*info);
        pad.net = netOf(m_file.word(placed, "net"));
        const Coord holeWide = length(from->slotY > 0 ? from->slotX : from->drill), holeHigh = length(from->slotY > 0 ? from->slotY : from->drill);
        const PadShapeOf none;
        const PadShapeOf& top = from->pads.empty() ? none : from->pads.front();
        const PadShapeOf& bottom = from->pads.empty() ? none : from->pads.back();
        if (holeWide <= 0 || from->layers == 1) {
            const int last = static_cast<int>(m_copper.size()) - 1;
            if (from->layers == 1 && from->start != 0 && from->start != last) {
                m_to.note("Pads on inner layers were left out.");
                return;
            }
            pad.type = PadType::Smd;
            const bool far = from->layers == 1 ? from->start == last && last > 0 : top.type == 0;
            if (const auto made = padFrom(*from, far ? bottom : top, pad, far)) part.pads.push_back(*made);
            if (from->layers > 1 && !far && bottom.type != 0) if (const auto made = padFrom(*from, bottom, pad, true)) part.pads.push_back(*made);
            return;
        }
        pad.drill = holeWide, pad.drillHeight = holeHigh == holeWide ? 0 : holeHigh;
        const auto size = [](const PadShapeOf& one) { return static_cast<double>(one.width) * one.height; };
        // The smallest copper of all layers goes through; where the outer layers have more, a pad of theirs lies over it.
        const PadShapeOf* least = nullptr;
        for (const PadShapeOf& one : from->pads) if (one.type != 0 && (!least || size(one) < size(*least))) least = &one;
        const bool bare = !least || (std::abs(length(least->width)) <= holeWide && std::abs(length(least->height)) <= holeHigh && least->type != 0x16);
        const bool copper = std::any_of(from->pads.begin(), from->pads.end(), [&](const PadShapeOf& one) { return one.type != 0 && (one.type == 0x16 || length(one.width) > holeWide || length(one.height) > holeHigh); });
        if (!copper || (bare && !from->plated)) {
            pad.type = PadType::Mechanical, pad.shape = holeWide == holeHigh ? PadShape::Circle : PadShape::Oval;
            pad.width = holeWide, pad.height = holeHigh, pad.net = 0;
            if (copper) m_to.note("Copper round holes that are not plated was left out.");
            part.pads.push_back(pad);
            return;
        }
        if (!from->plated) m_to.note("Pads with a hole that is not plated came over as plated ones.");
        // Layers without any copper at the hole: the narrowest ring there is.
        PadShapeOf ring;
        if (bare || std::any_of(from->pads.begin(), from->pads.end(), [](const PadShapeOf& one) { return one.type == 0; })) {
            const auto wide = [&](Coord hole) { return static_cast<std::int32_t>(std::lround(static_cast<double>(hole + 2 * std::min<Coord>(fromMm(0.05), hole / 4)) / m_scale)); };
            ring.type = holeWide == holeHigh ? 0x02 : 0x0B, ring.width = wide(holeWide), ring.height = wide(holeHigh);
            least = &ring;
            m_board.rules.minAnnularRing = std::min(m_board.rules.minAnnularRing, fromMm(0.05));
        }
        pad.type = PadType::ThroughHole, pad.innerWhereUsed = from->innerWhereUsed && m_copper.size() > 2;
        if (const auto made = padFrom(*from, *least, pad, false)) part.pads.push_back(*made);
        pad.type = PadType::Smd, pad.drill = pad.drillHeight = 0, pad.innerWhereUsed = false;
        for (const bool far : {false, true}) {
            const PadShapeOf& outer = far ? bottom : top;
            if (outer.type == 0 || outer == *least) continue;
            if (auto made = padFrom(*from, outer, pad, far)) made->noPaste = true, part.pads.push_back(*made);
        }
    }

    // ---- drawings ----

    // The layer of a drawing here and whether it is on the back; none for what is not taken over.
    static std::optional<std::pair<DrawLayer, bool>> drawn(Place at) {
        const auto made = [](DrawLayer layer, bool back) { return std::make_optional(std::make_pair(layer, back)); };
        if (at.group == BoardGeometry) {
            if (at.layer == 0xEA || at.layer == 0xFD) return made(DrawLayer::Edge, at.layer == 0xEA);   // the older outline as "back"
            if (at.layer == 0xF0 || at.layer == 0xF1) return made(DrawLayer::Silkscreen, at.layer == 0xF0);
            if (at.layer == 0xED || at.layer == 0xEE) return made(DrawLayer::Mask, at.layer == 0xED);
        } else if (at.group == PackageGeometry) {
            if (at.layer == 0xF6 || at.layer == 0xF7) return made(DrawLayer::Silkscreen, at.layer == 0xF6);
            if (at.layer == 0xFC || at.layer == 0xFD) return made(DrawLayer::Fabrication, at.layer == 0xFC);
            if (at.layer == 0xFA || at.layer == 0xFB) return made(DrawLayer::Courtyard, at.layer == 0xFA);
            if (at.layer == 0xEC || at.layer == 0xED) return made(DrawLayer::Paste, at.layer == 0xEC);
            if (at.layer == 0xF3 || at.layer == 0xF4) return made(DrawLayer::Mask, at.layer == 0xF3);
        } else if (at.group == RefDes || at.group == ComponentValue || at.group == DeviceType) {
            if (at.layer == 0xFA || at.layer == 0xFB) return made(DrawLayer::Silkscreen, at.layer == 0xFA);
            if (at.layer == 0xFC || at.layer == 0xFD) return made(DrawLayer::Fabrication, at.layer == 0xFC);
        } else if (at.group == Manufacturing) {
            if (at.layer == 0xF3 || at.layer == 0xF4) return made(DrawLayer::Silkscreen, at.layer == 0xF3);
        }
        return std::nullopt;
    }

    // Where a point of the board is in a part.
    static Point inPart(const Footprint& part, Point p) {
        const Point turned = turnedRound({p.x - part.position.x, p.y - part.position.y}, {}, -part.rotation);
        return part.side == Side::Back ? Point{-turned.x, turned.y} : turned;
    }

    // Anything drawn, of the board or of a part. False when its layer is none of ours.
    void draw(const Thing& thing, Footprint* part) {
        const Place at = place(thing);
        const int copperLayer = layerOf(at);
        if (thing.kind != 0x0E && thing.kind != 0x14 && thing.kind != 0x24 && thing.kind != 0x28) return;
        if (copperLayer >= 0 && at.group != Boundary) {
            copperDrawing(thing, at.group == AntiEtch || plane(copperLayer), copperLayer);
            return;
        }
        if (at.group == BoardGeometry && nameOf(at).find("CUTOUT") != std::string::npos) {
            if (std::vector<Point> ring = areaOf(thing); ring.size() >= 3) m_cuts.push_back(std::move(ring));
            return;
        }
        const auto layer = drawn(at);
        if (!layer) {
            if (at.group == BoardGeometry || at.group == PackageGeometry || at.group == Manufacturing || at.group == DrawingFormat) m_to.note("Drawings and texts on layers of their own (notes, frames, drill legends) were left out.");
            return;
        }
        if (layer->first == DrawLayer::Edge) {
            const int which = layer->second ? 1 : 0;
            if (thing.kind == 0x14) for (const Piece& piece : pieces(m_file.word(thing, "first"), m_file.word(thing, "key"))) edge(pointsOf(piece), m_edges[which]);
            else if (std::vector<Point> ring = areaOf(thing); ring.size() >= 3) m_outlines[which].push_back(std::move(ring));
            return;
        }
        FootprintGraphic graphic;
        graphic.layer = layer->first, graphic.back = part ? layer->second != (part->side == Side::Back) : layer->second;
        std::vector<FootprintGraphic>& into = part ? part->graphics : m_board.drawings;
        const auto local = [&](Point p) { return part ? inPart(*part, p) : p; };
        if (thing.kind == 0x0E || thing.kind == 0x24 || (thing.kind == 0x28 && ((shapeFlags(thing) & 1) != 0 || layer->first == DrawLayer::Courtyard))) {
            graphic.kind = FootprintGraphic::Kind::Polygon;
            graphic.points = areaOf(thing);
            if (graphic.points.size() < 3) return;
            graphic.filled = layer->first != DrawLayer::Courtyard && layer->first != DrawLayer::Fabrication;
            if (graphic.filled && thing.kind == 0x28) graphic.points = withHoles(std::move(graphic.points), holesOf(thing));
            if (!graphic.filled) graphic.width = fromMm(0.05);
            for (Point& p : graphic.points) p = local(p);
            into.push_back(graphic);
            return;
        }
        for (const Piece& piece : pieces(m_file.word(thing, "first"), m_file.word(thing, "key"))) {
            graphic.width = piece.width > 0 ? piece.width : fromMm(layer->first == DrawLayer::Silkscreen ? 0.12 : 0.05);
            graphic.points.clear();
            if (piece.arc && piece.a == piece.b) {
                graphic.kind = FootprintGraphic::Kind::Circle, graphic.a = local(piece.centre), graphic.b = {};
                graphic.radius = radiusOf(piece);
            } else if (piece.arc) {
                graphic.kind = FootprintGraphic::Kind::Arc, graphic.a = local(piece.a), graphic.b = local(piece.b);
                graphic.radius = part && part->side == Side::Back ? -bowOf(piece) : bowOf(piece);
            } else {
                if (piece.a == piece.b) continue;
                graphic.kind = FootprintGraphic::Kind::Line, graphic.a = local(piece.a), graphic.b = local(piece.b), graphic.radius = 0;
            }
            into.push_back(graphic);
        }
    }
    static void edge(const std::vector<Point>& run, std::vector<std::pair<Point, Point>>& into) {
        for (std::size_t i = 1; i < run.size(); ++i) if (run[i - 1] != run[i]) into.push_back({run[i - 1], run[i]});
    }
    static Coord radiusOf(const Piece& piece) {
        return static_cast<Coord>(std::llround(std::hypot(static_cast<double>(piece.a.x - piece.centre.x), static_cast<double>(piece.a.y - piece.centre.y))));
    }
    // The height of the bow over the line from end to end; to the left of the way (clockwise) it is positive.
    static Coord bowOf(const Piece& piece) {
        const double height = static_cast<double>(radiusOf(piece)) * (1 - std::cos(std::abs(piece.sweep) / 2 * kPi / 180));
        return static_cast<Coord>(std::llround(piece.sweep < 0 ? height : -height));
    }

    // Copper that is on no net of the list: letters, marks; and where a pour is to stay away.
    void copperDrawing(const Thing& thing, bool isVoid, int layer) {
        if (thing.kind == 0x14) {
            for (const Piece& piece : pieces(m_file.word(thing, "first"), m_file.word(thing, "key"))) {
                if (!isVoid) line(piece, 0, layer, true);
                else {
                    const std::vector<Point> run = pointsOf(piece);
                    for (std::size_t i = 1; i < run.size(); ++i) voidLine(run[i - 1], run[i], piece.width, layer);
                }
            }
            return;
        }
        std::vector<Point> ring = areaOf(thing);
        if (ring.size() < 3) return;
        if (isVoid) keepOut(std::move(ring), layer, false, false);
        else solid(thing, 0, layer);
    }
    void voidLine(Point a, Point b, Coord width, int layer) {
        const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y), size = std::hypot(dx, dy), half = static_cast<double>(width) / 2;
        if (size <= 0 || half <= 0) return;
        const Point along{static_cast<Coord>(std::llround(dx / size * half)), static_cast<Coord>(std::llround(dy / size * half))}, across{-along.y, along.x};
        keepOut({{a.x - along.x + across.x, a.y - along.y + across.y}, {a.x - along.x - across.x, a.y - along.y - across.y}, {b.x + along.x - across.x, b.y + along.y - across.y}, {b.x + along.x + across.x, b.y + along.y + across.y}}, layer, false, false);
    }
    void keepOut(std::vector<Point> ring, int layer, bool tracks, bool vias, bool parts = false) {
        if (ring.size() < 3) return;
        Keepout made;
        made.layer = layer < 0 ? -1 : here(layer), made.outline = std::move(ring), made.tracks = tracks, made.vias = vias, made.parts = parts;
        if (parts) made.copper = false;
        m_board.keepouts.push_back(std::move(made));
    }
    void line(const Piece& piece, int net, int layer, bool drawing) {
        if (piece.width <= 0) return;
        Track track;
        track.net = net, track.layer = here(layer), track.width = piece.width, track.drawing = drawing;
        if (piece.arc && piece.a == piece.b) {   // a full turn: two halves
            const Point other{2 * piece.centre.x - piece.a.x, 2 * piece.centre.y - piece.a.y};
            track.a = piece.a, track.b = other, track.bow = radiusOf(piece);
            m_board.tracks.push_back(track);
            std::swap(track.a, track.b);
            m_board.tracks.push_back(track);
            return;
        }
        if (piece.a == piece.b) return;
        track.a = piece.a, track.b = piece.b, track.bow = piece.arc ? bowOf(piece) : 0;
        m_board.tracks.push_back(track);
    }
    void solid(const Thing& shape, int net, int layer) {
        Zone zone;
        zone.net = net, zone.layer = here(layer), zone.solid = zone.keepIslands = true;
        zone.outline = areaOf(shape);
        if (zone.outline.size() < 3) return;
        if (shape.kind == 0x28) zone.outline = withHoles(std::move(zone.outline), holesOf(shape));
        zone.minWidth = fromMm(0.05);
        zone.priority = 100'000;   // no pour takes its place
        m_board.zones.push_back(std::move(zone));
    }

    // ---- texts ----

    std::optional<FootprintGraphic> textOf(const Thing& wrapper) {
        FootprintGraphic made;
        made.kind = FootprintGraphic::Kind::Text;
        made.text = asUtf8(m_file.words(wrapper));
        const std::uint32_t font = m_file.word(wrapper, "font");
        const std::size_t index = font & 0xFF;
        if (made.text.empty() || index == 0 || index > m_fonts.size()) return std::nullopt;
        const File::Letters& letters = m_fonts[index - 1];
        made.a = point(wrapper, "x", "y"), made.rotation = angle(wrapper);
        made.size = length(letters.height);
        if (made.size <= 0) return std::nullopt;
        made.width = letters.pen > 0 ? length(letters.pen) : made.size / 8;
        if (letters.width > 0) made.stretch = std::clamp(static_cast<double>(letters.width) / letters.height, 0.3, 3.0);
        const std::uint32_t side = (font >> 16) & 0xFF, turned = font >> 24;
        made.align = side == 2 ? 1 : side == 3 ? 0 : -1, made.valign = -1;
        made.mirrored = turned == 1 || turned == 3;
        return made;
    }
    // A text always reads the right way up here: one written upside down is put where it was, from its other end.
    static void upright(FootprintGraphic& text, double onBoard) {
        const double turn = std::fmod(onBoard + 720, 360);
        if (turn > 90 && turn <= 270) text.align = -text.align, text.valign = -text.valign;
    }

    // ---- parts ----

    void footprint(const Thing& def, const Thing& placed) {
        Footprint part;
        part.name = asUtf8(m_file.text(m_file.word(def, "name")));
        part.position = point(placed, "x", "y"), part.rotation = angle(placed);
        part.side = m_file.byte(placed, 2) != 0 ? Side::Back : Side::Front;
        const std::uint32_t key = m_file.word(placed, "key");
        const Thing* inst = m_file.find(m_file.word(placed, "inst"), 0x07);
        if (inst) part.reference = asUtf8(m_file.text(m_file.word(*inst, "ref")));
        for (const Thing* pad : m_file.chain(m_file.word(placed, "pads"), key, "nextpad")) if (pad->kind == 0x32) addPad(part, *pad);

        const auto texts = m_file.chain(m_file.word(placed, "texts"), key);
        // The value: as it is written at the part, else as a property of the part, else the kind of device.
        for (const Thing* text : texts) if (text->kind == 0x30 && place(*text).group == ComponentValue && part.value.empty()) part.value = asUtf8(m_file.words(*text));
        if (inst && (part.value.empty() || part.value.find('*') != std::string::npos)) {
            part.value.clear();
            for (const File::Property& one : m_file.properties(m_file.word(*inst, "field"), m_file.word(*inst, "key"))) if (one.code == 0x02 && one.isText) part.value = asUtf8(one.text);
            if (part.value.empty()) {
                const auto kind = m_kinds.find(m_file.word(*inst, "key"));
                if (m_kinds.empty()) kinds();
                const auto now = kind != m_kinds.end() ? kind : m_kinds.find(m_file.word(*inst, "key"));
                if (now != m_kinds.end()) part.value = now->second;
            }
        }
        bool named = false;
        for (const Thing* text : texts) {
            if (text->kind != 0x30) continue;
            m_partTexts.insert(m_file.word(*text, "key"));
            const Place at = place(*text);
            const auto layer = drawn(at);
            if (!layer) continue;
            std::optional<FootprintGraphic> made = textOf(*text);
            if (!made) continue;
            made->layer = layer->first, made->back = layer->second != (part.side == Side::Back);
            made->mirrored = made->mirrored != layer->second;
            made->a = inPart(part, made->a);
            upright(*made, made->rotation);
            made->rotation = std::fmod((part.side == Side::Back ? part.rotation - made->rotation : made->rotation - part.rotation) + 720, 360);
            if (at.group == RefDes && (made->text == part.reference || made->text.find('*') != std::string::npos)) made->text = "${REFERENCE}";
            else if (at.group == ComponentValue && made->text == part.value) made->text = "${VALUE}";
            else if (at.group == DeviceType) continue;
            named = named || made->text == "${REFERENCE}";
            part.graphics.push_back(*made);
        }
        for (const char* list : {"graphics", "assembly", "areas"}) for (const Thing* one : m_file.chain(m_file.word(placed, list), key)) {
            if (area(*one, &part)) continue;
            draw(*one, &part);
        }
        if (part.reference.empty()) {   // a mark, a dimension, a hole: a thing of the board alone
            if (part.pads.empty() && part.graphics.empty()) return;
            part.reference = "M" + std::to_string(++m_marks), named = true;
            for (FootprintGraphic& one : part.graphics) if (one.text == "${REFERENCE}") one.text.clear();
            part.graphics.erase(std::remove_if(part.graphics.begin(), part.graphics.end(), [](const FootprintGraphic& one) { return one.kind == FootprintGraphic::Kind::Text && one.text.empty(); }), part.graphics.end());
        }
        if (!named) {
            FootprintGraphic text;
            text.kind = FootprintGraphic::Kind::Text, text.text = "${REFERENCE}", text.layer = DrawLayer::Fabrication, text.size = fromMm(1), text.width = fromMm(0.15);
            part.graphics.push_back(text);
        }
        m_board.footprints.push_back(std::move(part));
    }
    int m_marks = 0;
    std::map<std::uint32_t, std::string> m_kinds;   // of each part, by its key: what device it is
    void kinds() {
        for (const Thing* component : m_file.chain(File::Components)) {
            if (component->kind != 0x06) continue;
            std::string name;
            for (const File::Property& one : m_file.properties(m_file.word(*component, "field"), m_file.word(*component, "key"))) if (one.code == 0x02 && one.isText) name = one.text;
            if (name.empty()) name = m_file.text(m_file.word(*component, "device"));
            for (const Thing* inst : m_file.chain(m_file.word(*component, "inst"), m_file.word(*component, "key"))) if (inst->kind == 0x07) m_kinds[m_file.word(*inst, "key")] = asUtf8(name);
        }
    }

    // ---- tracks, vias, copper shapes ----

    void copper() {
        const auto items = [&](const Thing& link, int net) {
            if (link.kind != 0x04) return;
            for (const Thing* one : m_file.chain(m_file.word(link, "item"), m_file.word(link, "key"))) {
                if (one->kind == 0x05) {
                    const Place at = place(*one);
                    const int layer = layerOf(at);
                    if (at.group != Etch || layer < 0) continue;   // the spokes of thermal reliefs are laid anew
                    for (const Piece& piece : pieces(m_file.word(*one, "first"), m_file.word(*one, "key"))) line(piece, net, layer, net == 0);
                } else if (one->kind == 0x33) {
                    via(*one, net);
                } else if (one->kind == 0x28) {
                    const Place at = place(*one);
                    if (at.group == Etch && layerOf(at) >= 0) m_fills[m_file.word(*one, "key")] = {one, net, layerOf(at)};
                }
            }
        };
        for (const Thing* net : m_file.chain(File::Nets)) {
            const auto known = m_nets.find(m_file.word(*net, "key"));
            if (net->kind != 0x1B || known == m_nets.end()) continue;
            for (const Thing* link : m_file.chain(m_file.word(*net, "assign"), m_file.word(*net, "key"))) items(*link, known->second);
        }
        for (const Thing* link : m_file.chain(File::Unassigned)) items(*link, 0);
        if (m_openVias + m_coveredVias > 0) m_board.rules.viasCovered = m_coveredVias >= m_openVias;
    }

    void via(const Thing& thing, int net) {
        const Padstack* from = stack(m_file.word(thing, "stack"));
        if (!from) return;
        Via made;
        made.innerWhereUsed = from->innerWhereUsed && m_copper.size() > 2;
        made.net = net, made.position = point(thing, "x", "y"), made.drill = length(from->drill);
        for (const PadShapeOf& pad : from->pads) if (pad.type != 0) { made.diameter = length(std::abs(pad.width)); break; }
        if (made.drill <= 0) made.drill = made.diameter / 2;
        if (made.diameter <= made.drill) made.diameter = made.drill * 2;
        if (made.drill <= 0) return;
        const int all = static_cast<int>(m_copper.size());
        if (from->layers > 1 && from->layers < all && from->start + from->layers <= all) made.from = here(from->start), made.to = here(from->start + from->layers - 1);
        ++(from->maskTop.type == 0 && from->maskBottom.type == 0 ? m_coveredVias : m_openVias);
        m_board.vias.push_back(made);
    }

    // ---- poured areas and keepouts ----

    static double sizeOf(const std::vector<Point>& ring) {
        double sum = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Point p = ring[i], q = ring[(i + 1) % ring.size()];
            sum += static_cast<double>(p.x) * static_cast<double>(q.y) - static_cast<double>(q.x) * static_cast<double>(p.y);
        }
        return std::abs(sum) / 2;
    }

    // An area where something may not be; false when it is none.
    bool area(const Thing& thing, const Footprint*) {
        const Place at = place(thing);
        if (at.group != RouteKeepout && at.group != ViaKeepout && at.group != PackageKeepout) return false;
        // On the front 0xFC, on the back 0xFB, on all 0xFD; lower numbers are layers by the list of copper.
        const int last = static_cast<int>(m_copper.size()) - 1;
        const int layer = at.layer == 0xFC ? 0 : at.layer == 0xFB ? last : at.layer < static_cast<int>(m_copper.size()) ? at.layer : -1;
        std::vector<Point> ring = areaOf(thing);
        if (at.group == PackageKeepout) keepOut(std::move(ring), layer, true, true, true);
        else keepOut(std::move(ring), layer, at.group == RouteKeepout, at.group == ViaKeepout);
        return true;
    }

    // The table a boundary shares with its fills, over the groups between.
    const Thing* tableOf(std::uint32_t key, const char* way) const {
        for (int depth = 0; depth < 8; ++depth) {
            const Thing* thing = m_file.find(key);
            if (!thing) return nullptr;
            if (thing->kind == 0x2C) return thing;
            if (thing->kind != 0x26) return nullptr;
            key = m_file.word(*thing, way);
        }
        return nullptr;
    }

    void pours() {
        std::set<std::uint32_t> poured, tables;
        std::vector<std::pair<double, std::size_t>> sizes;
        const auto add = [&](std::vector<Point> ring, int net, int layer) {
            if (ring.size() < 3) return;
            Zone zone;
            zone.net = net, zone.layer = here(layer), zone.padConnection = PadConnection::Thermal;
            zone.minWidth = fromMm(0.1);
            sizes.push_back({sizeOf(ring), m_board.zones.size()});
            zone.outline = std::move(ring);
            m_board.zones.push_back(std::move(zone));
        };
        for (const auto list : {File::Shapes, File::Areas}) {
            for (const Thing* thing : m_file.chain(list)) {
                if (area(*thing, nullptr)) continue;
                const Place at = place(*thing);
                if (at.group != Boundary || layerOf(at) < 0) continue;
                int net = 0, ofFill = 0;
                bool many = false;
                const Thing* table = thing->kind == 0x28 ? tableOf(m_file.word(*thing, "table"), "member") : nullptr;
                if (table) {
                    tables.insert(m_file.word(*table, "key"));
                    if (const Thing* array = m_file.find(m_file.word(*table, "array"), 0x37)) {
                        for (const std::uint32_t key : m_file.pointers(*array)) {
                            if (const auto known = m_nets.find(key); known != m_nets.end()) net = known->second;
                            if (const auto fill = m_fills.find(key); fill != m_fills.end()) {
                                poured.insert(key);
                                if (fill->second.net > 0) many = many || (ofFill > 0 && ofFill != fill->second.net), ofFill = fill->second.net;
                            }
                        }
                    }
                }
                if (net == 0 && !many) net = ofFill;
                if (net == 0) {
                    m_to.note("Poured areas without a net were left out.");
                    continue;
                }
                add(areaOf(*thing), net, layerOf(at));
            }
        }
        for (const auto& [key, fill] : m_fills) {
            if (poured.count(key)) continue;
            // Pieces of a pour its list leaves out still name its table.
            if (const Thing* group = m_file.find(m_file.word(*fill.shape, "table"), 0x26); group && fill.net > 0) {
                if (const Thing* table = tableOf(m_file.word(*group, "group"), "group"); table && tables.count(m_file.word(*table, "key"))) continue;
            }
            // A plane drawn as its negative has no clearance of its own: it is poured.
            if (plane(fill.layer) && fill.net > 0) add(areaOf(*fill.shape), fill.net, fill.layer);
            else solid(*fill.shape, fill.net, fill.layer);
        }
        // A small area inside a large one of another net goes first.
        std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (std::size_t i = 0; i < sizes.size(); ++i) m_board.zones[sizes[i].second].priority = static_cast<int>(i);
    }

    // ---- what is drawn on the board, its outline ----

    void drawings() {
        for (const auto list : {File::Shapes, File::Areas, File::Graphics}) {
            for (const Thing* thing : m_file.chain(list)) {
                const int group = place(*thing).group;
                if (group == Boundary || group == RouteKeepout || group == ViaKeepout || group == PackageKeepout) continue;
                draw(*thing, nullptr);
            }
        }
        for (const Thing& thing : m_file.things) {
            if (thing.kind != 0x30 || m_partTexts.count(m_file.word(thing, "key"))) continue;
            const Place at = place(thing);
            const int layer = layerOf(at);
            const auto drawnAt = drawn(at);
            if (at.group == RefDes || at.group == ComponentValue || at.group == DeviceType) continue;
            if (layer < 0 && !drawnAt) {
                if (at.group == BoardGeometry || at.group == Manufacturing || at.group == DrawingFormat) m_to.note("Drawings and texts on layers of their own (notes, frames, drill legends) were left out.");
                continue;
            }
            std::optional<FootprintGraphic> made = textOf(thing);
            if (!made) continue;
            if (layer >= 0) {   // letters in copper
                if (at.group != Etch) continue;
                made->back = layer == static_cast<int>(m_copper.size()) - 1;
                made->mirrored = made->mirrored != made->back;
                PlacedGraphic placed;
                placed.graphic = &*made, placed.back = made->back, placed.points = {made->a}, placed.text = made->text, placed.rotation = made->rotation;
                Track track;
                track.layer = here(layer), track.width = made->width, track.drawing = true;
                for (const auto& [from, to] : placedTextStrokes(placed)) if (from != to) track.a = from, track.b = to, m_board.tracks.push_back(track);
                continue;
            }
            if (drawnAt->first == DrawLayer::Edge) continue;
            made->layer = drawnAt->first, made->back = drawnAt->second, made->mirrored = made->mirrored != made->back;
            m_board.drawings.push_back(*made);
        }
    }

    void outline() {
        for (int which = 0; which < 2; ++which) {   // the outline of the design, else the older one
            if (!m_edges[which].empty() && !ringsOf(m_edges[which], 20'000, m_outlines[which])) {
                if (m_outlines[which].empty()) {   // drawn without quite meeting
                    const auto bridges = bridgesOf(m_edges[which], 20'000, 1'000'000);
                    m_edges[which].insert(m_edges[which].end(), bridges.begin(), bridges.end());
                    ringsOf(m_edges[which], 20'000, m_outlines[which]);
                } else {
                    m_to.note("A part of the board outline is not a closed line and was left out.");
                }
            }
            if (!m_outlines[which].empty()) {
                m_to.closed = m_outlines[which];
                break;
            }
        }
        m_to.closed.insert(m_to.closed.end(), m_cuts.begin(), m_cuts.end());
        // One drawn twice is one.
        std::vector<std::vector<Point>> once;
        for (std::vector<Point>& ring : m_to.closed) {
            const double size = sizeOf(ring);
            const auto low = [](const std::vector<Point>& r) { Point p = r[0]; for (Point q : r) p = {std::min(p.x, q.x), std::min(p.y, q.y)}; return p; };
            const bool again = std::any_of(once.begin(), once.end(), [&](const auto& other) {
                const Point a = low(ring), b = low(other);
                return std::abs(a.x - b.x) < 50'000 && std::abs(a.y - b.y) < 50'000 && std::abs(sizeOf(other) - size) < 0.002 * size;
            });
            if (!again && size > 0) once.push_back(std::move(ring));
        }
        m_to.closed = std::move(once);
    }

    // ---- widths and clearances ----

    void rules() {
        struct Set { std::string name; Coord width = 0, clearance = 0, gap = 0; };
        std::map<std::uint32_t, Set> sets;
        const Set* usual = nullptr;
        const bool late = m_file.version >= 172;
        const auto lower = [](std::string words) { for (char& c : words) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return words; };
        for (const Thing* thing : m_file.chain(File::Sets)) {
            if (thing->kind != 0x1D) continue;
            const std::vector<std::int32_t> values = m_file.constraints(*thing);
            if (values.empty()) continue;
            const std::uint32_t id = m_file.word(*thing, "name");
            Set set;
            set.name = asUtf8(m_file.text(id));
            if (set.name.empty()) {   // "@lib.lib(sch_1):\10MIL\"
                for (const File::Property& one : m_file.properties(m_file.word(*thing, "field"), m_file.word(*thing, "key"))) {
                    const std::size_t from = one.text.rfind(":\\");
                    if (!one.isText || from == std::string::npos) continue;
                    set.name = asUtf8(one.text.substr(from + 2));
                    while (!set.name.empty() && set.name.back() == '\\') set.name.pop_back();
                }
            }
            if (set.name.empty() && !late && (id >> 24) == 0x03) set.name = asUtf8(m_file.definedName(id & 0x00FFFFFFu));
            if (set.name.empty()) set.name = "Set " + std::to_string(sets.size() + 1);
            set.width = length(values[late ? 1 : 0]), set.clearance = length(values[late ? 4 : 1]), set.gap = length(values[7]);
            sets[id] = set;
        }
        if (sets.size() > 1) m_to.note("Spacing rules between classes of nets and those of areas were not read: each net has one clearance.");
        for (const auto& [id, set] : sets) if (lower(set.name) == "default") usual = &set;
        if (!usual && sets.size() == 1) usual = &sets.begin()->second;
        Rules& r = m_board.rules;
        const auto sane = [](Coord value) { return value >= fromMm(0.03) && value <= fromMm(20); };
        if (usual) {
            if (sane(usual->width)) r.trackWidth = usual->width;
            if (sane(usual->clearance)) r.clearance = usual->clearance;
            if (sane(usual->gap)) r.pairGap = usual->gap;
        }
        std::map<std::string, NetClass> classes;
        for (const Thing* net : m_file.chain(File::Nets)) {
            const auto known = m_nets.find(m_file.word(*net, "key"));
            if (net->kind != 0x1B || known == m_nets.end()) continue;
            const Set* own = nullptr;
            Coord least = 0;
            const auto look = [&](std::uint32_t head, std::uint32_t owner) {
                for (const File::Property& one : m_file.properties(head, owner)) {
                    if (one.code == 0x55 && !one.isText && least == 0) least = length(static_cast<std::int32_t>(one.number));
                    if (one.code != 0x1A0 || own) continue;
                    for (const auto& [id, set] : sets) if (one.isText ? set.name == one.text : id == one.number) own = &set;
                }
            };
            look(m_file.word(*net, "field"), m_file.word(*net, "key"));
            // A pair or a group of matched nets carries it for its nets.
            if (!own) if (const Thing* table = tableOf(m_file.word(*net, "match"), "group")) look(m_file.word(*table, "field"), m_file.word(*table, "key"));
            if (own == usual) own = nullptr;
            const bool wider = sane(least) && least != (own ? own->width : r.trackWidth);
            if (!own && !wider) continue;
            std::string name = own ? own->name : std::string();
            if (wider) {
                const long hundredths = std::lround(toMm(least) * 100);
                name += (name.empty() ? "" : " ") + std::to_string(hundredths / 100) + "." + (hundredths % 100 < 10 ? "0" : "") + std::to_string(hundredths % 100) + " mm";
            }
            NetClass& made = classes[name];
            made.name = name;
            if (own && sane(own->width)) made.trackWidth = own->width;
            if (own && sane(own->clearance)) made.clearance = own->clearance;
            if (own && sane(own->gap)) made.pairGap = own->gap, made.pairWidth = made.trackWidth;
            if (wider) made.trackWidth = least;
            made.patterns.push_back(m_board.nets[static_cast<std::size_t>(known->second)].name);
        }
        for (auto& [name, one] : classes) m_board.rules.classes.push_back(std::move(one));
        // Allegro leaves the room of the clearance round the pins of a pour, and joins them by lines of the usual width.
        for (Zone& zone : m_board.zones) if (!zone.solid) zone.thermalGap = std::max(r.clearance, fromMm(0.1)), zone.spokeWidth = std::clamp(r.trackWidth, fromMm(0.1), fromMm(0.5));
        // What the maker can do is not in the file: at least what the board has.
        for (const Track& track : m_board.tracks) if (!track.drawing) r.minTrackWidth = std::min(r.minTrackWidth, track.width);
        std::map<std::pair<Coord, Coord>, int> usualVia;
        for (const Via& one : m_board.vias) {
            r.minViaDrill = std::min(r.minViaDrill, one.drill), r.minViaDiameter = std::min(r.minViaDiameter, one.diameter);
            r.minAnnularRing = std::min(r.minAnnularRing, (one.diameter - one.drill) / 2), r.minHole = std::min(r.minHole, one.drill);
            ++usualVia[{one.diameter, one.drill}];
        }
        if (!usualVia.empty()) {
            const auto most = std::max_element(usualVia.begin(), usualVia.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
            r.viaDiameter = most->first.first, r.viaDrill = most->first.second;
        }
    }
};

// A pad stands in a pour of its net, and no line of its thermal relief comes to the copper there: Allegro turned them or
// joined the pad whole, which the pour does not say in a place that is known. Such a pad is joined whole.
void joinWhole(Board& board) {
    if (std::none_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return !zone.solid; })) return;
    const Connectivity copper = findConnectivity(board);
    // Conductors with more of a pour than the ends of lines that come to nothing, which lie close round their pad.
    std::map<int, std::vector<std::size_t>> padsOf;
    for (std::size_t i = 0; i < copper.items.size(); ++i) if (copper.items[i].kind == CopperItem::Kind::Pad && copper.items[i].net > 0) padsOf[copper.group[i]].push_back(i);
    std::set<int> poured;
    for (std::size_t i = 0; i < copper.items.size(); ++i) {
        const CopperItem& item = copper.items[i];
        if (item.kind != CopperItem::Kind::Zone || poured.count(copper.group[i])) continue;
        const Vec2 low = item.shape.min(), high = item.shape.max();
        const double round = static_cast<double>(board.zones[static_cast<std::size_t>(item.index)].thermalGap) + 0.2e6;
        const std::vector<std::size_t>& pads = padsOf[copper.group[i]];
        const bool end = std::any_of(pads.begin(), pads.end(), [&](std::size_t p) {
            const Vec2 from = copper.items[p].shape.min(), to = copper.items[p].shape.max();
            return low.x >= from.x - round && low.y >= from.y - round && high.x <= to.x + round && high.y <= to.y + round;
        });
        if (!end) poured.insert(copper.group[i]);
    }
    std::map<std::pair<int, int>, std::vector<const Zone*>> pours;   // by net and layer
    for (const Zone& zone : board.zones) if (!zone.solid) pours[{zone.net, zone.layer}].push_back(&zone);
    for (std::size_t i = 0; i < copper.items.size(); ++i) {
        const CopperItem& item = copper.items[i];
        if (item.kind != CopperItem::Kind::Pad || item.wall || item.net <= 0 || poured.count(copper.group[i])) continue;
        Footprint& part = board.footprints[static_cast<std::size_t>(item.index)];
        Pad& pad = part.pads[static_cast<std::size_t>(item.padIndex)];
        const Vec2 centre = toVec(padPosition(part, pad));
        for (int layer = 0; layer < board.copperLayers && !pad.pour; ++layer) {
            const auto here = pours.find({item.net, layer});
            if (here == pours.end() || !item.onLayer(layer)) continue;
            for (const Zone* zone : here->second) if (insidePolygon(centre, zone->outline)) { pad.pour = PadConnection::Solid; break; }
        }
    }
}

}  // namespace

bool isAllegroBoard(const std::string& head) {
    if (head.size() < 12) return false;
    std::uint32_t magic = 0;
    for (int i = 3; i >= 0; --i) magic = (magic << 8) | static_cast<std::uint8_t>(head[static_cast<std::size_t>(i)]);
    return File::versionOf(magic) != 0;
}

void importAllegroBoard(const std::string& bytes, Board& board, KicadProjectReport* report) {
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        const File file(bytes);
        TextBoard into(made, told);
        Allegro(file, into).read();
        into.finish();
        joinWhole(made);
    });
}

Board importAllegroProject(const std::string& path, KicadProjectReport* report) {
    Board board;
    board.name = std::filesystem::path(path).stem().string();
    importAllegroBoard(readTextFile(path), board, report);
    return board;
}

}  // namespace ctrleda::io
