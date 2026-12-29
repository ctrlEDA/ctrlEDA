// Boards of Easy-PC and DesignSpark PCB.
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>

#include "EasyPcParts.h"
#include "Rings.h"
#include "TextBoard.h"
#include "ctrleda/core/StrokeFont.h"
#include "ctrleda/io/EasyPc.h"

namespace ctrleda::io {

using namespace core;
using namespace easypc;

namespace {

constexpr double kPi = 3.14159265358979323846;

Point turned(Point p, double degrees) {
    Placed made;
    made.turn = degrees;
    return made(p);
}

class Maker {
public:
    Maker(const Design& design, TextBoard& to) : m_design(design), m_to(to), m_board(to.board) {}

    void make() {
        layers();
        nets();
        rules();
        for (const Item* one : those(m_design.boards, What::Board)) outline(*one);
        for (const Item* one : those(m_design.parts, What::ComponentInstance)) component(*one);
        for (const Item* one : those(m_design.pads, What::FreePad)) alone(*one);
        for (const Item* one : those(m_design.nets, What::Net)) routes(*one);
        areas();
        for (const Item* one : those(m_design.texts, What::FreeText)) text(*one);
        if (std::any_of(m_board.zones.begin(), m_board.zones.end(), [](const Zone& zone) { return zone.net == 0; }) || std::any_of(m_board.tracks.begin(), m_board.tracks.end(), [](const Track& track) { return track.net == 0 && !track.drawing; })) m_to.adopt();
    }

private:
    const Design& m_design;
    TextBoard& m_to;
    Board& m_board;
    std::map<const Item*, int> m_copper, m_nets;                                  // layer -> copper layer; net -> number
    std::map<const Item*, std::pair<DrawLayer, bool>> m_drawn;                    // layer -> that of drawings, whether the back one
    std::map<std::pair<DrawLayer, bool>, const Item*> m_openings;                 // mask and paste, by their side
    int m_pads = 0;

    int last() const { return m_board.copperLayers - 1; }
    bool sane(Coord value) const { return value >= fromMm(0.03) && value <= fromMm(20); }

    // ---- layers, nets, rules ----

    void layers() {
        const std::vector<const Item*> all = those(m_design.layers, What::Layer);
        int inner = 0;
        for (const Item* one : all) if (one->usage == kElectrical && one->side == 2) ++inner;
        if (inner > 62) throw Damaged("The file of Easy-PC cannot be read: the file is damaged");
        m_board.copperLayers = inner + 2;
        int next = 0;
        for (const Item* one : all) {
            if (one->usage == kElectrical) m_copper[one] = one->side == 0 ? 0 : one->side == 1 ? last() : ++next;
            if (one->usage != kNonElectrical) continue;
            const std::string name = small((one->style ? one->style->name : one->text) + " " + one->name);
            const auto says = [&](std::initializer_list<const char*> any) { return std::any_of(any.begin(), any.end(), [&](const char* what) { return name.find(what) != std::string::npos; }); };
            const DrawLayer layer = says({"paste"}) ? DrawLayer::Paste : says({"silk"}) ? DrawLayer::Silkscreen : says({"resist", "solder mask", "soldermask"}) ? DrawLayer::Mask : says({"assembly", "fabrication"}) ? DrawLayer::Fabrication
                                    : says({"glue", "adhesive"}) ? DrawLayer::Adhesive : says({"placement", "courtyard"}) ? DrawLayer::Courtyard : DrawLayer::Comments;
            const std::pair<DrawLayer, bool> made{layer, one->side == 1};
            m_drawn[one] = made;
            if (layer == DrawLayer::Mask || layer == DrawLayer::Paste) m_openings.emplace(made, one);
        }
    }
    void nets() {
        std::set<std::string> taken;
        for (const Item* one : those(m_design.nets, What::Net)) {
            std::string name = withBars(one->name);
            if (name.empty()) name = "$";
            while (!taken.insert(name).second) name += "'";
            m_nets[one] = m_board.addNet(name);
        }
    }
    int numberOf(const Item* net) const {
        const auto found = m_nets.find(net);
        return found == m_nets.end() ? 0 : found->second;
    }
    int spacing(int a, int b) const {
        const Item* table = as(m_design.spacings, What::Spacings);
        int made = -1;
        if (table) for (const auto& [key, value] : table->values) if (key == (a << 16 | b) || key == (b << 16 | a)) made = std::max(made, value);
        return made;
    }
    void rules() {
        Rules& r = m_board.rules;
        std::set<Coord> gaps;
        for (const int a : {kTrack, kPad, kVia, kShape}) for (const int b : {kTrack, kPad, kVia, kShape}) if (a <= b && sane(nm(spacing(a, b)))) gaps.insert(nm(spacing(a, b)));
        if (!gaps.empty()) r.clearance = *gaps.begin();
        if (gaps.size() > 1) m_to.note("The clearance of the board is the least the rules of Easy-PC ask between any two kinds of copper.");
        Coord edge = 0;
        for (const int a : {kTrack, kPad, kVia, kShape}) if (const Coord gap = nm(spacing(kBoard, a)); sane(gap) && (edge == 0 || gap < edge)) edge = gap;
        if (edge > 0) r.edgeClearance = edge;

        const auto widthOf = [](const Item& of) { return std::max(as(of.style, What::TrackStyle) ? nm(of.style->size) : 0, as(of.node, What::TrackStyle) ? nm(of.node->size) : 0); };
        const Item* usual = as(m_design.defaults, What::Defaults);
        std::map<const Item*, std::vector<std::string>> of;
        for (const Item* one : those(m_design.nets, What::Net)) if (as(one->netClass, What::NetClass)) of[one->netClass].push_back(m_board.nets[static_cast<std::size_t>(m_nets[one])].name);
        for (const Item* one : those(m_design.classes, What::NetClass)) {
            const Item* via = as(one->symbol, What::PadStyle);
            const Coord width = widthOf(*one), wide = via ? nm(via->size) : 0, drill = via ? nm(via->drill) : 0;
            const bool standard = usual && small(usual->name) == small(one->name);
            if (standard) {
                if (sane(width)) r.trackWidth = width;
                if (drill > 0 && wide > drill && sane(wide)) r.viaDiameter = wide, r.viaDrill = drill;
                continue;
            }
            if (!of.count(one)) continue;
            NetClass made;
            made.name = one->name.empty() ? "class" : one->name, made.patterns = of[one];
            if (sane(width)) made.trackWidth = width;
            r.classes.push_back(std::move(made));
        }
    }

    // ---- lines ----

    static Coord widthOf(const Item& thing) { return as(thing.style, What::LineStyle) ? nm(thing.style->size) : 0; }
    static bool whole(const Item& thing) { return thing.filled && as(thing.shape, What::Shape) && thing.shape->closed; }

    void outline(const Item& from) {
        const Item* shape = as(from.shape, What::Shape);
        if (!shape) return;
        const std::vector<Point> ring = ringOf(shape);
        if (shape->closed && ring.size() >= 3) m_to.closed.push_back(ring);
        else m_to.edge(ring);
        for (std::vector<Point>& hole : cutoutsOf(shape)) m_to.closed.push_back(std::move(hole));
    }
    void track(const Piece& piece, Coord width, int net, int layer, bool drawing) {
        if (piece.a == piece.b || width <= 0) return;
        Track made;
        made.net = net, made.layer = layer, made.a = piece.a, made.b = piece.b, made.width = width, made.bow = piece.bow(), made.drawing = drawing;
        m_board.tracks.push_back(made);
    }
    static void draw(const Item& from, std::pair<DrawLayer, bool> on, const Placed& placed, std::vector<FootprintGraphic>& into) {
        const Coord width = widthOf(from);
        FootprintGraphic graphic;
        graphic.layer = on.first, graphic.back = on.second, graphic.width = width;
        const auto moved = [&](std::vector<Point> ring) { for (Point& p : ring) p = placed(p); return ring; };
        if (whole(from)) {
            std::vector<std::vector<Point>> holes;
            for (std::vector<Point>& hole : cutoutsOf(from.shape)) holes.push_back(moved(std::move(hole)));
            graphic.kind = FootprintGraphic::Kind::Polygon, graphic.filled = true, graphic.points = withHoles(moved(ringOf(from.shape)), holes);
            if (graphic.points.size() >= 3) into.push_back(graphic);
            return;
        }
        std::vector<const Item*> shapes{from.shape};
        if (from.shape) shapes.insert(shapes.end(), from.shape->more.begin(), from.shape->more.end());
        for (const Item* shape : shapes) {
            const std::vector<Piece> pieces = piecesOf(shape);
            if (pieces.size() == 2 && std::abs(pieces[0].sweep) == 180 && pieces[0].sweep == pieces[1].sweep && pieces[0].a == pieces[1].b) {   // two halves of a circle
                graphic.kind = FootprintGraphic::Kind::Circle, graphic.a = placed(pieces[0].centre);
                graphic.radius = static_cast<Coord>(std::llround(std::hypot(static_cast<double>(pieces[0].a.x - pieces[0].centre.x), static_cast<double>(pieces[0].a.y - pieces[0].centre.y))));
                into.push_back(graphic);
                continue;
            }
            for (const Piece& piece : pieces) {
                const Piece one = placed(piece);
                if (one.a == one.b) continue;
                graphic.a = one.a, graphic.b = one.b, graphic.radius = one.bow(), graphic.kind = graphic.radius != 0 ? FootprintGraphic::Kind::Arc : FootprintGraphic::Kind::Line;
                into.push_back(graphic);
            }
        }
    }

    // ---- texts ----

    // A text where it is written on the board; the letters are three quarters of the height and stand a sixteenth of three
    // over the place. Every letter is as wide as the text is high.
    std::optional<FootprintGraphic> written(const Item& from, const std::string& words) const {
        const Item* style = as(from.style, What::TextStyle);
        const auto drawn = m_drawn.find(from.layer);
        const auto copper = m_copper.find(from.layer);
        if (words.empty() || !style || style->size <= 0 || (drawn == m_drawn.end() && copper == m_copper.end())) return std::nullopt;
        FootprintGraphic made;
        made.kind = FootprintGraphic::Kind::Text, made.text = words, made.rotation = std::fmod(from.angle / 1000.0 + 720, 360);
        const Coord high = nm(style->size);
        made.size = high * 3 / 4, made.width = !as(style->style, What::TypeFont) && style->third > 0 ? nm(style->third) : made.size / 8;
        if (!as(style->style, What::TypeFont)) {
            std::size_t longest = 0, letters = 0;
            std::string line, widest;
            const auto end = [&] { if (letters > longest) longest = letters, widest = line; line.clear(), letters = 0; };
            for (const char c : words) if (c == '\n') end(); else line += c, letters += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
            end();
            const Coord own = textWidth(widest, made.size);
            if (own > 0 && longest > 1) made.stretch = std::clamp((static_cast<double>(longest) - 0.35) * static_cast<double>(high) * style->length / 100 / static_cast<double>(own), 0.4, 2.5);
        }
        if (drawn != m_drawn.end()) made.layer = drawn->second.first, made.back = drawn->second.second;
        else made.back = copper->second == last() && last() > 0;
        made.align = from.align == 1 ? 1 : from.align == 2 ? 0 : -1, made.valign = 1;
        const Point up = turned({0, high * 15 / 16}, made.rotation);
        made.a = pointOf(from.at), made.a = {made.a.x + up.x, made.a.y + up.y};
        made.mirrored = from.mirrored != made.back;
        // A text always reads the right way up here: one written upside down is put where it was, from its other end.
        if (made.rotation > 90.01 && made.rotation <= 270.01) made.align = -made.align, made.valign = -made.valign;
        return made;
    }
    void text(const Item& from) {
        std::optional<FootprintGraphic> made = written(from, withBars(from.text));
        if (!made) return;
        const auto copper = m_copper.find(from.layer);
        if (copper == m_copper.end()) {
            m_board.drawings.push_back(*made);
            return;
        }
        PlacedGraphic drawn;
        drawn.graphic = &*made, drawn.back = made->back, drawn.points = {made->a}, drawn.text = made->text, drawn.rotation = made->rotation;
        for (const auto& [a, b] : placedTextStrokes(drawn)) {
            Piece piece;
            piece.a = a, piece.b = b;
            track(piece, made->width, 0, copper->second, true);
        }
    }
    // A text of the board as one of a part on it.
    static FootprintGraphic ofPart(FootprintGraphic made, const Footprint& part) {
        const Point inside = turned({made.a.x - part.position.x, made.a.y - part.position.y}, -part.rotation);
        const bool back = part.side == Side::Back;
        made.a = back ? Point{-inside.x, inside.y} : inside;
        made.back = made.back != back;
        made.rotation = std::fmod((back ? part.rotation - made.rotation : made.rotation - part.rotation) + 720, 360);
        return made;
    }

    // ---- pads ----

    struct Shape {
        int kind = 0, size = 0, length = 0, third = 0;
    };
    // A shape of copper round (0, 0) of the pad.
    bool shaped(const Shape& from, Pad& pad) {
        pad.width = nm(from.size), pad.height = nm(from.length > 0 ? from.length : from.size), pad.outline.clear();
        if (from.size <= 0 || pad.height <= 0) return false;
        const Coord w = pad.width / 2, h = pad.height / 2;
        switch (from.kind) {
        case 0: pad.height = pad.width, pad.shape = PadShape::Circle; break;
        case 1: pad.height = pad.width, pad.shape = PadShape::Rect; break;
        case 2: pad.shape = PadShape::Rect; break;
        case 3: pad.shape = pad.width == pad.height ? PadShape::Circle : PadShape::Oval; break;
        case 7: pad.shape = PadShape::RoundRect, pad.cornerRatio = std::clamp(static_cast<double>(nm(from.third)) / static_cast<double>(std::min(pad.width, pad.height)), 0.0, 0.5); break;
        case 4: {   // flat at its foot, round at its head
            const Coord half = std::max(w / 2, h), foot = half - w;
            pad.shape = PadShape::Polygon, pad.height = 2 * half, pad.outline = {{-w, -half}, {w, -half}, {w, foot}};
            for (int i = 1; i < 16; ++i) pad.outline.push_back({static_cast<Coord>(std::llround(static_cast<double>(w) * std::cos(kPi * i / 16))), foot + static_cast<Coord>(std::llround(static_cast<double>(w) * std::sin(kPi * i / 16)))});
            pad.outline.push_back({-w, foot});
            break;
        }
        case 8: pad.shape = PadShape::Polygon, pad.outline = {{w, 0}, {0, h}, {-w, 0}, {0, -h}}; break;
        case 9: {
            pad.height = pad.width;
            const Coord c = static_cast<Coord>(std::llround(static_cast<double>(w) * std::tan(kPi / 8)));
            pad.shape = PadShape::Polygon, pad.outline = {{w, c}, {c, w}, {-c, w}, {-w, c}, {-w, -c}, {-c, -w}, {c, -w}, {w, -c}};
            break;
        }
        default:
            pad.shape = PadShape::Rect;
            m_to.note("Pads of a shape that is not known here came over as rectangles of their size.");
        }
        return true;
    }
    std::optional<Pad> padFrom(const Item& from, const Item& style, Point at) {
        // On which copper it lies: a layer of its own, or a set of them.
        const Item* layer = as(from.layer, What::Layer);
        const bool all = !layer || (layer->usage == kSet && layer->side == 3);
        const auto own = m_copper.find(layer);
        const bool back = !all && (layer->usage == kSet ? layer->side == 1 : own != m_copper.end() && own->second == last());
        if (!all && layer->usage != kSet && own == m_copper.end()) return std::nullopt;
        const bool hole = style.drill > 0, slot = hole && style.drillShape != 0 && style.drillLength > 0 && style.drillLength != style.drill;

        const std::vector<const Item*> others = those(style.shapes, What::PadException);
        const Shape base{style.type, style.size, style.length, style.third};
        const auto on = [&](const Item* here) -> std::optional<Shape> {   // what a layer has in place of it
            for (const Item* one : others) if (one->layer == here) return Shape{one->type, one->size, one->length, one->third};
            return std::nullopt;
        };
        std::map<int, Shape> copper;
        for (const auto& [item, index] : m_copper) copper[index] = on(item).value_or(base);
        const auto same = [](const Shape& a, const Shape& b) { return a.kind == b.kind && a.size == b.size && a.length == b.length && a.third == b.third; };
        const auto onLayer = [&](int index) { const auto found = copper.find(index); return found == copper.end() ? base : found->second; };
        Shape use = onLayer(back ? last() : 0);
        if (hole && use.size <= 0) use = onLayer(last()).size > 0 ? onLayer(last()) : base;

        Pad pad;
        const bool any = shaped(use, pad);
        if (!any && !hole) return std::nullopt;
        pad.offset = at, pad.rotation = std::fmod(from.angle / 1000.0 + 720, 360);
        if (!hole) {
            if (all) m_to.note("Pads on all layers without a hole came over on the front.");
            pad.type = PadType::Smd, pad.opposite = back;
        } else {
            Coord wide = nm(style.drill), high = slot ? nm(style.drillLength) : wide;
            if (slot && style.mirrored) std::swap(wide, high);
            pad.drill = wide, pad.drillHeight = high == wide ? 0 : high;
            const bool ring = any && (pad.width > wide || pad.height > high);
            pad.type = style.plated || ring ? PadType::ThroughHole : PadType::Mechanical;
            if (!style.plated && ring) m_to.note("Pads with a hole that is not plated came over as plated ones.");
            if (!ring) {
                pad.shape = wide == high ? PadShape::Circle : PadShape::Oval, pad.outline.clear(), pad.width = wide, pad.height = high;
                if (pad.type == PadType::ThroughHole) {
                    const Coord rim = std::min<Coord>(fromMm(0.05), std::min(wide, high) / 4);
                    pad.width += 2 * rim, pad.height += 2 * rim;
                }
            }
            bool bare = last() > 1;
            for (int i = 1; i < last(); ++i) bare = bare && onLayer(i).size <= 0;
            pad.innerWhereUsed = bare && pad.type == PadType::ThroughHole;
        }
        if (pad.type == PadType::Mechanical) return pad;
        if (any && hole) {
            for (int i = 1; i <= last(); ++i) {
                const Shape there = onLayer(i);
                if (same(there, use) || (there.size <= 0 && i < last() && pad.innerWhereUsed)) continue;
                Pad other;
                if (!shaped(there, other)) other.width = other.height = 0;
                pad.forms[i == last() ? kFarForm : i] = formOf(other);
            }
        }
        if (pad.type == PadType::ThroughHole) m_board.rules.minAnnularRing = std::min(m_board.rules.minAnnularRing, std::max<Coord>(std::min(pad.width - pad.drill, pad.height - (pad.drillHeight > 0 ? pad.drillHeight : pad.drill)) / 2, 0));
        // The openings of the mask and of the paste: a shape of their own, or the pad and what the kind of the layer adds.
        const auto margin = [&](DrawLayer kind, bool& open) -> Coord {
            open = true;
            const auto found = m_openings.find({kind, back});
            if (found == m_openings.end()) return std::numeric_limits<Coord>::min();   // the file has no such layer: as is usual
            const Item* type = as(found->second->style, What::LayerType);
            open = !type || (all ? type->allInstances : type->surfaceInstances);
            if (!open) return 0;
            const std::optional<Shape> other = on(found->second);
            if (other && other->size <= 0) return open = false, 0;
            const int size = other ? other->size : use.size;
            const Coord more = !type || type->type == 0 ? 0 : type->type == 1 ? nm(type->size) : nm(std::int64_t{type->size} * size / 100);
            return nm(size - use.size) / 2 + more;
        };
        bool open = true;
        const Coord mask = margin(DrawLayer::Mask, open);
        if (!open) pad.maskExpansion = -std::max(pad.width, pad.height);
        else if (mask != std::numeric_limits<Coord>::min()) pad.maskExpansion = mask;
        if (pad.type == PadType::Smd) {
            const Coord paste = margin(DrawLayer::Paste, open);
            if (!open) pad.noPaste = true;
            else if (paste != std::numeric_limits<Coord>::min() && paste != 0) pad.pasteShrink = -paste;
        }
        return pad;
    }

    // ---- parts ----

    void component(const Item& from) {
        const Said said = saidOf(from);
        const Item* component = as(from.symbol, What::Component);
        const Item* laid = component ? as(component->node, What::PcbComponent) : nullptr;
        for (const Item* placed : those(from.pads, What::SymbolInstance)) {
            const Item* symbol = as(placed->symbol, What::Symbol);
            if (placed->number != -1 || !placed->shown || !symbol) continue;
            Placed local;
            local.origin = pointOf(symbol->at);
            Footprint part;
            part.reference = from.name, part.name = symbol->name, part.value = said.value, part.fields = said.fields;
            std::replace_if(part.reference.begin(), part.reference.end(), [](char c) { return c == ' ' || c == '\n' || c == '\t'; }, '_');
            part.position = pointOf(placed->at), part.rotation = std::fmod(placed->angle / 1000.0 + 720, 360), part.side = placed->mirrored ? Side::Back : Side::Front;

            const std::vector<const Item*> pads = those(symbol->pads, What::FreePad);
            const std::map<int, std::string> names = padNames(laid, pads);
            std::map<const Item*, const Item*> instances;
            for (const Item* one : those(placed->pads, What::PadInstance)) instances[one->symbol] = one;
            for (const Item* one : pads) {
                const auto instance = instances.find(one);
                const Item* style = instance != instances.end() && as(instance->second->style, What::PadStyle) ? instance->second->style : as(one->style, What::PadStyle);
                if (!style) continue;
                std::optional<Pad> pad = padFrom(*one, *style, local(pointOf(one->at)));
                if (!pad) continue;
                pad->name = names.at(one->number);
                if (instance != instances.end()) pad->net = numberOf(netOf(instance->second->node));
                part.pads.push_back(std::move(*pad));
            }
            for (const Item* one : those(symbol->shapes, What::Copper)) shapeOfPart(*one, local, part);
            // Texts of the footprint keep to its own places.
            for (const Item* one : those(symbol->texts, What::FreeText)) {
                if (std::optional<FootprintGraphic> made = written(*one, withBars(one->text))) made->a = local(made->a), part.graphics.push_back(*made);
            }
            bool named = false, valued = false;
            for (const Item* one : those(placed->positions, What::ValuePosition)) {
                const bool name = (one->types & kReference) != 0 && !named, value = !name && (one->types & (kComponentName | kValues)) != 0 && !valued;
                if (!one->shown || (!name && !value)) continue;
                std::optional<FootprintGraphic> made = written(*one, name ? part.reference : part.value);
                if (!made) continue;
                (name ? named : valued) = true;
                made->text = name ? "${REFERENCE}" : "${VALUE}";
                part.graphics.push_back(ofPart(*made, part));
            }
            if (!named) {   // it is not to be seen on the board
                FootprintGraphic hidden;
                hidden.kind = FootprintGraphic::Kind::Text, hidden.text = "${REFERENCE}", hidden.layer = DrawLayer::Fabrication, hidden.size = fromMm(1), hidden.width = fromMm(0.15);
                part.graphics.push_back(hidden);
            }
            m_board.footprints.push_back(std::move(part));
        }
    }
    void shapeOfPart(const Item& from, const Placed& local, Footprint& part) {
        if (const auto drawn = m_drawn.find(from.layer); drawn != m_drawn.end()) {
            draw(from, drawn->second, local, part.graphics);
            return;
        }
        const auto copper = m_copper.find(from.layer);
        if (copper == m_copper.end()) return;
        if (!whole(from) || (copper->second != 0 && copper->second != last())) {
            m_to.note("Lines of copper drawn in parts were left out.");
            return;
        }
        std::vector<Point> ring = withHoles(ringOf(from.shape), cutoutsOf(from.shape));
        if (ring.size() < 3) return;
        for (Point& p : ring) p = local(p);
        Point low = ring[0], high = low;
        for (Point p : ring) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
        Pad pad;
        pad.offset = {(low.x + high.x) / 2, (low.y + high.y) / 2}, pad.width = high.x - low.x, pad.height = high.y - low.y, pad.shape = PadShape::Polygon;
        for (Point p : ring) pad.outline.push_back({p.x - pad.offset.x, p.y - pad.offset.y});
        pad.type = PadType::Smd, pad.opposite = copper->second != 0, pad.noPaste = true, pad.maskExpansion = -std::max(pad.width, pad.height);
        // It belongs to the pad that lies in it.
        for (const Pad& other : part.pads) {
            if (other.type == PadType::Mechanical || (other.type == PadType::Smd && other.opposite != pad.opposite) || !insidePolygon(toVec(other.offset), ring)) continue;
            pad.name = other.name, pad.net = other.net;
            break;
        }
        part.pads.push_back(std::move(pad));
    }
    // A pad on the board that is of no part.
    void alone(const Item& from) {
        const Item* style = as(from.style, What::PadStyle);
        std::optional<Pad> pad = style ? padFrom(from, *style, {}) : std::nullopt;
        if (!pad) return;
        pad->net = numberOf(netOf(from.node));
        if (pad->type != PadType::Mechanical) pad->name = "1";
        Footprint part;
        const auto taken = [&](const std::string& name) { return std::any_of(m_board.footprints.begin(), m_board.footprints.end(), [&](const Footprint& one) { return one.reference == name; }); };
        const char* letters = pad->type == PadType::Mechanical ? "H" : "PAD";
        do part.reference = letters + std::to_string(++m_pads); while (taken(part.reference));
        part.name = style->name, part.position = pointOf(from.at);
        FootprintGraphic hidden;
        hidden.kind = FootprintGraphic::Kind::Text, hidden.text = "${REFERENCE}", hidden.layer = DrawLayer::Fabrication, hidden.size = fromMm(1), hidden.width = fromMm(0.15);
        part.graphics.push_back(hidden);
        part.pads.push_back(std::move(*pad));
        m_board.footprints.push_back(std::move(part));
    }

    // ---- routes ----

    void routes(const Item& net) {
        const int number = numberOf(&net);
        std::set<const Item*> seen;
        for (const Item* node : those(net.pads, What::Node)) {
            const Item* via = as(node->symbol, What::Via);
            const Item* style = via ? as(via->style, What::PadStyle) : nullptr;
            if (!style || !seen.insert(via).second) continue;
            Via made;
            made.net = number, made.position = pointOf(via->at), made.diameter = nm(style->size), made.drill = nm(style->drill);
            if (made.drill <= 0) made.drill = made.diameter / 2;
            if (made.diameter <= made.drill) made.diameter = made.drill + fromMm(0.1);
            if (made.drill <= 0) continue;
            if (style->type != 0) m_to.note("Vias are round here: those of another shape came over with their size.");
            if (const Item* span = as(via->layer, What::LayerSpan)) {
                const auto from = m_copper.find(span->node), to = m_copper.find(span->node2);
                if (from != m_copper.end() && to != m_copper.end()) {
                    const int first = std::min(from->second, to->second), end = std::max(from->second, to->second);
                    if (first < end && (first > 0 || end < last())) made.from = first, made.to = end;
                }
            }
            m_board.vias.push_back(made);
        }
        for (const Item* connection : those(net.shapes, What::Connection)) {
            const Item* way = as(connection->shape, What::Track);
            const auto layer = way ? m_copper.find(way->layer) : m_copper.end();
            if (layer == m_copper.end()) continue;
            const std::vector<Piece> pieces = piecesOf(way);
            std::vector<const Item*> corners;
            for (const Item* one : way->items) if (as(one, What::Segment)) corners.push_back(one);
            for (std::size_t i = 0; i < pieces.size(); ++i) if (const Item* style = as(corners[i]->style, What::TrackStyle)) track(pieces[i], nm(style->size), number, layer->second, false);
        }
    }

    // ---- areas ----

    void areas() {
        std::set<const Item*> poured;
        for (const Item* one : those(m_design.areas, What::Area)) {
            const Item* shape = as(one->shape, What::Shape);
            const std::vector<Point> ring = ringOf(shape);
            if (!shape || ring.size() < 3) continue;
            const auto copper = m_copper.find(one->layer);
            const auto keep = [&](bool tracks, bool vias) {
                Keepout made;
                made.layer = copper == m_copper.end() ? -1 : copper->second, made.outline = ring, made.tracks = tracks, made.vias = vias;
                m_board.keepouts.push_back(std::move(made));
            };
            if (one->flags & 0x100) { keep(false, false); continue; }   // it keeps pours out
            if (one->type != 1) {
                const bool tracks = one->type == 0 && (one->flags & 0x2), vias = one->type == 0 && (one->flags & 0x8);
                if (tracks || vias) keep(tracks, vias);
                else m_to.note("Areas for parts or routes of their own were left out: here an area keeps things out.");
                continue;
            }
            if (copper == m_copper.end()) continue;
            const std::vector<const Item*> stored = those(one->shapes, What::Copper);
            poured.insert(stored.begin(), stored.end());
            const Item* net = as(one->net, What::Net);
            if (!net) {
                m_to.note("Poured areas without a net were left out.");
                continue;
            }
            Zone zone;
            zone.net = numberOf(net), zone.layer = copper->second, zone.name = one->name, zone.outline = ring;
            Coord gap = 0;
            for (const int kind : {kTrack, kPad, kVia, kShape}) if (const Coord here = nm(spacing(kShape, kind)); here > 0 && (gap == 0 || here < gap)) gap = here;
            gap += nm(std::max(net->size, 0));
            if (gap > m_board.rules.clearance && gap < fromMm(20)) zone.clearance = gap;
            // The pen the copper was laid with.
            for (const Item* piece : stored) if (const Coord pen = widthOf(*piece); pen > 0) { zone.minWidth = std::clamp(pen, fromMm(0.05), fromMm(0.5)); break; }
            relief(zone, stored);
            m_board.zones.push_back(std::move(zone));
            for (std::vector<Point>& hole : cutoutsOf(shape)) {
                Keepout made;
                made.layer = copper->second, made.outline = std::move(hole), made.tracks = made.vias = false;
                m_board.keepouts.push_back(std::move(made));
            }
        }
        for (const Item* one : those(m_design.coppers, What::Copper)) if (!poured.count(one)) copperShape(*one);
        // A layer of copper with a net is a plane.
        for (const auto& [layer, index] : m_copper) {
            const Item* net = as(layer->net, What::Net);
            if (!net) continue;
            Zone zone;
            zone.net = numberOf(net), zone.layer = index, zone.name = layer->name, zone.padConnection = PadConnection::Thermal;
            const Coord gap = nm(m_design.isolation), spoke = nm(m_design.thermal);
            if (sane(gap)) zone.thermalGap = gap, zone.clearance = gap;
            if (sane(spoke)) zone.spokeWidth = spoke;
            m_board.zones.push_back(std::move(zone));
        }
    }
    // Whether the copper that was poured covers the pads of its net whole or comes to them by lines.
    void relief(Zone& zone, const std::vector<const Item*>& stored) const {
        const Coord gap = nm(m_design.isolation), spoke = nm(m_design.thermal);
        std::vector<std::vector<Point>> copper;
        std::vector<std::vector<std::vector<Point>>> holes;
        for (const Item* piece : stored) if (whole(*piece)) copper.push_back(ringOf(piece->shape)), holes.push_back(cutoutsOf(piece->shape));
        int covered = 0, apart = 0;
        for (const Footprint& part : m_board.footprints) {
            for (const Pad& pad : part.pads) {
                if (pad.net != zone.net || pad.type == PadType::Mechanical || (pad.type == PadType::Smd && ((part.side == Side::Back) != pad.opposite ? last() : 0) != zone.layer)) continue;
                const Vec2 at = toVec(padPosition(part, pad));
                if (!insidePolygon(at, zone.outline)) continue;
                bool in = false;
                for (std::size_t i = 0; i < copper.size() && !in; ++i) in = insidePolygon(at, copper[i]) && std::none_of(holes[i].begin(), holes[i].end(), [&](const std::vector<Point>& hole) { return insidePolygon(at, hole); });
                ++(in ? covered : apart);
            }
        }
        if (copper.empty() || covered >= apart) return;
        zone.padConnection = PadConnection::Thermal;
        if (sane(gap)) zone.thermalGap = gap;
        if (sane(spoke)) zone.spokeWidth = std::max(spoke, zone.minWidth);
    }
    void copperShape(const Item& from) {
        if (const auto drawn = m_drawn.find(from.layer); drawn != m_drawn.end()) {
            draw(from, drawn->second, {}, m_board.drawings);
            return;
        }
        const auto layer = m_copper.find(from.layer);
        if (layer == m_copper.end()) return;
        int net = 0;
        for (const Item* one : those(from.pads, What::CopperTerminal)) if (net == 0) net = numberOf(netOf(one->node));
        if (!whole(from)) {
            std::vector<const Item*> shapes{from.shape};
            if (from.shape) shapes.insert(shapes.end(), from.shape->more.begin(), from.shape->more.end());
            for (const Item* shape : shapes) for (const Piece& piece : piecesOf(shape)) track(piece, widthOf(from), net, layer->second, false);
            return;
        }
        Zone zone;
        zone.net = net, zone.layer = layer->second, zone.solid = true, zone.keepIslands = true, zone.outline = withHoles(ringOf(from.shape), cutoutsOf(from.shape));
        if (zone.outline.size() >= 3) m_board.zones.push_back(std::move(zone));
    }
};

}  // namespace

bool isEasyPcBoard(const std::string& bytes) { return kindOfFile(bytes) == 1; }

void importEasyPcBoard(const std::string& bytes, Board& board, KicadProjectReport* report) {
    if (!isEasyPcBoard(bytes)) throw std::runtime_error("This is no board of Easy-PC or DesignSpark PCB");
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        const Design design = readDesign(bytes);
        TextBoard into(made, told);
        Maker(design, into).make();
        into.limits();
        into.finish();
        into.joinWhole();
        fillZones(made);
    });
}

}  // namespace ctrleda::io
