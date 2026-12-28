// P-CAD saved as ASCII: "ACCEL_ASCII", then lists in round brackets. Lengths are in the unit of the file, or carry
// their own; y runs up, angles against the clock.

#include <cctype>
#include <cstdlib>
#include <map>
#include <stdexcept>

#include "TextBoard.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/TextBoards.h"

namespace ctrleda::io {

using namespace core;

namespace {

struct Node {
    std::string name;                 // the first word, in lower case
    std::vector<std::string> words;   // those after it
    std::vector<Node> inside;

    const Node* child(const char* called) const {
        for (const Node& one : inside) if (one.name == called) return &one;
        return nullptr;
    }
    std::string word(std::size_t i = 0) const { return i < words.size() ? words[i] : std::string(); }
    std::string of(const char* called) const { const Node* one = child(called); return one ? one->word() : std::string(); }
};

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

Node parse(const std::string& text) {
    std::size_t i = text.find('(');
    std::vector<Node> stack;
    stack.push_back({});
    bool named = true;   // the word that comes is the name of the list
    while (i < text.size()) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (c == '(') {
            if (stack.size() > 60) throw std::runtime_error("The board of P-CAD cannot be read: the file is damaged");
            stack.push_back({}), named = false, ++i;
        } else if (c == ')') {
            if (stack.size() < 2) throw std::runtime_error("The board of P-CAD cannot be read: the file is damaged");
            Node made = std::move(stack.back());
            stack.pop_back();
            stack.back().inside.push_back(std::move(made));
            named = true, ++i;
        } else {
            std::string word;
            if (c == '"') {
                for (++i; i < text.size() && text[i] != '"'; ++i) {
                    if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\\')) ++i;
                    word += text[i];
                }
                ++i;
            } else {
                while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '(' && text[i] != ')') word += text[i++];
            }
            if (!named) stack.back().name = lower(word), named = true;
            else stack.back().words.push_back(word);
        }
    }
    if (stack.size() != 1) throw std::runtime_error("The board of P-CAD cannot be read: the file is damaged");
    return std::move(stack.back());
}

class Pcad {
public:
    Pcad(const std::string& text, TextBoard& into) : m_to(into), m_board(into.board) {
        if (text.substr(0, 200).find("ACCEL_ASCII") == std::string::npos) throw std::runtime_error("This is not a board of PADS, P-CAD or gEDA saved as text. PADS and P-CAD write one with File > Export or Save As, kind ASCII");
        m_top = parse(text);
        if (const Node* head = m_top.child("asciiheader")) {
            const std::string unit = lower(head->of("fileunits"));
            m_unit = unit == "mm" ? 1e6 : 25400;
        }
        for (const Node& one : m_top.inside) {
            if (one.name == "library") m_library = &one;
            else if (one.name == "netlist") m_netlist = &one;
            else if (one.name == "pcbdesign") m_design = &one;
        }
        if (!m_design) throw std::runtime_error("The board of P-CAD cannot be read: the file is damaged");
    }

    void read() {
        layers();
        styles();
        if (m_netlist) {
            for (const Node& net : m_netlist->inside) {
                if (net.name != "net") continue;
                const int index = netCalled(net.word());
                for (const Node& pin : net.inside) {
                    if (pin.name != "node") continue;
                    // "U1" "3", or in one text "U1 3"
                    std::string part = pin.word(0), number = pin.word(1);
                    if (const std::size_t gap = part.find(' '); number.empty() && gap != std::string::npos) number = part.substr(gap + 1), part = part.substr(0, gap);
                    m_pinNet[part + "\n" + number] = index;
                }
            }
        }
        for (const Node& one : m_design->inside) if (one.name == "multilayer") multilayer(one);
        for (const Node& one : m_design->inside) if (one.name == "layercontents") contents(one);
    }

private:
    TextBoard& m_to;
    Board& m_board;
    Node m_top;
    const Node* m_library = nullptr;
    const Node* m_netlist = nullptr;
    const Node* m_design = nullptr;
    double m_unit = 25400;
    std::map<int, int> m_copper;                     // number of the layer in the file -> copper layer here
    std::map<int, std::pair<DrawLayer, bool>> m_drawn;
    std::map<std::string, const Node*> m_padStyles, m_viaStyles, m_textStyles, m_patterns, m_components;
    std::map<std::string, int> m_pinNet;

    Coord length(const std::string& value, const std::string& unit = {}) const {
        char* end = nullptr;
        const double number = std::strtod(value.c_str(), &end);
        const std::string own = lower(!unit.empty() && !std::isdigit(static_cast<unsigned char>(unit[0])) ? unit : end);
        const double nm = number * (own == "mm" ? 1e6 : own == "mil" ? 25400 : own == "in" ? 25.4e6 : own == "um" ? 1e3 : m_unit);
        if (!(std::abs(nm) < 1e13)) throw std::runtime_error("The board of P-CAD cannot be read: the file is damaged");
        return static_cast<Coord>(std::llround(nm));
    }
    Coord length(const Node& in, const char* called, Coord otherwise = 0) const {
        const Node* one = in.child(called);
        return one && !one->words.empty() ? length(one->word(0), one->word(1)) : otherwise;
    }
    // "(pt 1 2)", or with units "(pt 1 mm 2 mm)"
    Point point(const Node& pt) const {
        const std::vector<std::string>& w = pt.words;
        if (w.size() >= 4) return {length(w[0], w[1]), length(w[2], w[3])};
        return {length(pt.word(0)), length(pt.word(1))};
    }
    static std::vector<const Node*> pointsOf(const Node& in) {
        std::vector<const Node*> points;
        for (const Node& one : in.inside) if (one.name == "pt") points.push_back(&one);
        return points;
    }
    static double angle(const Node& in, const char* called = "rotation") { return std::strtod(in.of(called).c_str(), nullptr); }
    int netCalled(const std::string& name) {
        if (name.empty()) return 0;
        const int known = m_board.findNet(name);
        return known > 0 ? known : m_board.addNet(name);
    }

    void layers() {
        std::vector<int> inner;
        for (const Node& one : m_design->inside) {
            if (one.name != "layerdef") continue;
            const int number = std::atoi(one.of("layernum").c_str());
            const std::string type = lower(one.of("layertype"));
            if (type != "signal" && type != "plane") continue;
            if (number > 2) inner.push_back(number);
            // A layer that is all copper of one net.
            const std::string net = one.of("netnameref");
            if (type == "plane" && !net.empty()) m_planes[number] = net;
        }
        m_copper[1] = 0;
        for (int number : inner) { const int index = static_cast<int>(m_copper.size()); m_copper[number] = index; }
        m_board.copperLayers = static_cast<int>(m_copper.size()) + 1;
        m_copper[2] = m_board.copperLayers - 1;
        m_drawn = {{4, {DrawLayer::Mask, false}}, {5, {DrawLayer::Mask, true}}, {6, {DrawLayer::Silkscreen, false}}, {7, {DrawLayer::Silkscreen, true}},
                   {8, {DrawLayer::Paste, false}}, {9, {DrawLayer::Paste, true}}, {10, {DrawLayer::Fabrication, false}}, {11, {DrawLayer::Fabrication, true}}};
    }
    std::map<int, std::string> m_planes;

    void styles() {
        if (!m_library) return;
        for (const Node& one : m_library->inside) {
            if (one.name == "padstyledef") m_padStyles[lower(one.word())] = &one;
            else if (one.name == "viastyledef") m_viaStyles[lower(one.word())] = &one;
            else if (one.name == "textstyledef") m_textStyles[lower(one.word())] = &one;
            else if (one.name == "patterndef" || one.name == "patterndefextended") m_patterns[lower(one.word())] = &one;
            else if (one.name == "compdef") m_components[lower(one.word())] = &one;
        }
    }

    // The shape on the layer of the part (or the other outer one when there is none), given by the number of the layer.
    static const Node* shapeOn(const Node& style, const char* shape, const char* layer) {
        for (const Node& one : style.inside) if (one.name == shape && one.of("layernumref") == layer) return &one;
        return nullptr;
    }

    Pad padOf(const Node& pad) {
        Pad made;
        made.name = pad.of("defaultpindes");
        if (made.name.empty()) made.name = pad.of("padnum");
        if (const Node* pt = pad.child("pt")) made.offset = point(*pt);
        made.rotation = angle(pad);
        const auto style = m_padStyles.find(lower(pad.of("padstyleref")));
        if (style == m_padStyles.end()) {
            m_to.note("Pads whose style is not in the file were left out.");
            return made;
        }
        made.drill = length(*style->second, "holediam");
        const Node* top = shapeOn(*style->second, "padshape", "1");
        const Node* bottom = shapeOn(*style->second, "padshape", "2");
        const auto size = [&](const Node* shape) { return shape ? std::max(length(*shape, "shapewidth"), length(*shape, "shapeheight")) : Coord{0}; };
        const bool polygon = top && top->child("shapeoutline");
        const Node* shape = polygon || size(top) > 0 ? top : bottom;
        if (!shape) return made;
        made.opposite = made.drill <= 0 && shape == bottom;
        made.width = length(*shape, "shapewidth"), made.height = length(*shape, "shapeheight");
        const std::string type = lower(shape->of("padshapetype"));
        made.type = made.drill > 0 ? PadType::ThroughHole : PadType::Smd;
        made.shape = type == "rect" ? PadShape::Rect : type == "rndrect" ? PadShape::RoundRect : made.width == made.height ? PadShape::Circle : PadShape::Oval;
        if (type == "ellipse" && made.width != made.height) m_to.note("Elliptic pads came over as oval ones.");
        if (const Node* outline = shape->child("shapeoutline")) {
            std::vector<Point> corners;
            for (const Node* pt : pointsOf(*outline)) corners.push_back(point(*pt));
            if (corners.size() >= 3) {
                Point low = corners[0], high = low;
                for (Point p : corners) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
                made.shape = PadShape::Polygon, made.width = 2 * std::max(std::abs(low.x), std::abs(high.x)), made.height = 2 * std::max(std::abs(low.y), std::abs(high.y));
                made.outline = corners;
            }
        }
        if (made.drill > 0 && (type == "mthole" || std::max(made.width, made.height) <= made.drill)) {
            made.type = PadType::Mechanical, made.shape = PadShape::Circle, made.width = made.height = made.drill;
        }
        if (lower(style->second->of("isholeplated")) == "false" && made.type == PadType::ThroughHole) m_to.note("Pads with a hole that is not plated came over as plated ones.");
        return made;
    }

    // A line, an arc or a text of a layer as a drawing.
    std::vector<Point> runOf(const Node& one) const {
        const std::vector<const Node*> pts = pointsOf(one);
        if (one.name == "line") return pts.size() >= 2 ? std::vector<Point>{point(*pts[0]), point(*pts[1])} : std::vector<Point>{};
        const auto turned = [](Point p, Point c) { return std::atan2(static_cast<double>(p.y - c.y), static_cast<double>(p.x - c.x)) * 180 / 3.14159265358979323846; };
        if (one.name == "triplepointarc" && pts.size() >= 3) {   // the centre, then from one end to the other against the clock
            const Point c = point(*pts[0]), a = point(*pts[1]), b = point(*pts[2]);
            double sweep = a == b ? 360 : turned(b, c) - turned(a, c);
            while (sweep <= 0) sweep += 360;
            return TextBoard::arc(a, c, sweep, &b);
        }
        if (one.name == "arc" && !pts.empty()) {
            const Point c = point(*pts[0]);
            const double radius = static_cast<double>(length(one, "radius")), start = angle(one, "startangle") * 3.14159265358979323846 / 180;
            return TextBoard::arc({c.x + static_cast<Coord>(std::llround(radius * std::cos(start))), c.y + static_cast<Coord>(std::llround(radius * std::sin(start)))}, c, angle(one, "sweepangle"));
        }
        return {};
    }
    std::vector<Point> polygonOf(const Node& in) const {
        std::vector<Point> corners;
        for (const Node* pt : pointsOf(in)) corners.push_back(point(*pt));
        while (corners.size() > 1 && corners.front() == corners.back()) corners.pop_back();
        return corners;
    }
    FootprintGraphic textOf(const Node& one, const std::string& words) const {
        FootprintGraphic text;
        text.kind = FootprintGraphic::Kind::Text;
        text.text = words;
        if (const Node* pt = one.child("pt")) text.a = point(*pt);
        text.rotation = angle(one);
        text.mirrored = lower(one.of("isflipped")) == "true";
        text.size = fromMm(1.27), text.width = fromMm(0.2);
        const auto style = m_textStyles.find(lower(one.of("textstyleref")));
        if (style != m_textStyles.end()) {
            if (const Node* font = style->second->child("font")) {
                // The height of the font counts the room of a line: capitals are lower.
                text.size = std::max<Coord>(length(*font, "fontheight", text.size) * 7 / 10, fromMm(0.1));
                text.width = std::max<Coord>(length(*font, "strokewidth", text.width), fromMm(0.02));
            }
        }
        const std::string where = lower(one.of("justify"));
        const auto has = [&](const char* side) { return where.find(side) != std::string::npos; };
        text.align = has("right") ? 1 : has("left") || where.empty() ? -1 : 0;
        text.valign = has("upper") ? 1 : has("lower") || where.empty() ? -1 : 0;
        return text;
    }

    Footprint patternOf(const std::string& name, const std::string& which) {
        Footprint part;
        part.name = name;
        const auto found = m_patterns.find(lower(name));
        if (found == m_patterns.end()) return part;
        const Node* pattern = found->second;
        if (const std::string original = pattern->of("originalname"); !original.empty()) part.name = original;
        const Node* body = pattern;
        for (const Node& one : pattern->inside) {
            if (one.name != "patterngraphicsdef") continue;
            if (body == pattern || (!which.empty() && one.of("patterngraphicsnamedef") == which)) body = &one;
        }
        for (const Node& one : body->inside) {
            if (one.name == "multilayer") {
                for (const Node& pad : one.inside) {
                    if (pad.name != "pad") continue;
                    const Pad made = padOf(pad);
                    if (made.width > 0) part.pads.push_back(made), m_padNum.push_back(pad.of("padnum"));
                }
            } else if (one.name == "layercontents") {
                const auto layer = m_drawn.find(std::atoi(one.of("layernumref").c_str()));
                if (layer == m_drawn.end()) {
                    if (one.inside.size() > 1) m_to.note("Drawings of footprints on layers of their own or in copper were left out.");
                    continue;
                }
                for (const Node& item : one.inside) draw(item, layer->second.first, layer->second.second, part.graphics);
            }
        }
        return part;
    }
    std::vector<std::string> m_padNum;   // of the pads of the pattern read last

    void draw(const Node& item, DrawLayer layer, bool back, std::vector<FootprintGraphic>& into) const {
        FootprintGraphic graphic;
        if (item.name == "text") {
            graphic = textOf(item, item.word());
            if (back) graphic.mirrored = !graphic.mirrored;   // on the back a text is mirrored by itself
            graphic.layer = layer, graphic.back = back;
            into.push_back(graphic);
        } else if (item.name == "pcbpoly") {
            graphic.kind = FootprintGraphic::Kind::Polygon, graphic.points = polygonOf(item), graphic.filled = true;
            graphic.layer = layer, graphic.back = back;
            if (graphic.points.size() >= 3) into.push_back(graphic);
        } else {
            const std::vector<Point> run = runOf(item);
            graphic.layer = layer, graphic.back = back, graphic.width = std::max<Coord>(length(item, "width", fromMm(0.15)), fromMm(0.02));
            for (std::size_t i = 1; i < run.size(); ++i) {
                if (run[i] == run[i - 1]) continue;
                graphic.a = run[i - 1], graphic.b = run[i];
                into.push_back(graphic);
            }
        }
    }

    const Node* instance(const std::string& reference) const {
        if (!m_netlist) return nullptr;
        for (const Node& one : m_netlist->inside) if (one.name == "compinst" && one.word() == reference) return &one;
        return nullptr;
    }

    void multilayer(const Node& all) {
        for (const Node& one : all.inside) {
            if (one.name == "pattern") {
                m_padNum.clear();
                Footprint part = patternOf(one.of("patternref"), one.of("patterngraphicsnameref"));
                part.reference = one.of("refdesref");
                if (part.pads.empty() && !m_patterns.count(lower(one.of("patternref")))) m_to.note("Parts whose footprint is not in the file stand on the board without pads.");
                const Node* inst = instance(part.reference);
                if (inst) part.value = inst->of("compvalue");
                // The pins as the part calls them.
                const auto component = inst ? m_components.find(lower(inst->of("compref"))) : m_components.end();
                if (component != m_components.end()) {
                    if (part.value.empty()) part.value = component->second->word();
                    const Node* attached = component->second->child("attachedpattern");
                    if (const Node* map = attached ? attached->child("padpinmap") : nullptr) {
                        std::string number;
                        for (const Node& entry : map->inside) {
                            if (entry.name == "padnum") number = entry.word();
                            else if (entry.name == "comppinref") for (std::size_t i = 0; i < part.pads.size(); ++i) if (m_padNum[i] == number) part.pads[i].name = entry.word();
                        }
                    }
                }
                const bool flipped = lower(one.of("isflipped")) == "true";
                part.side = flipped ? Side::Back : Side::Front;
                if (const Node* pt = one.child("pt")) part.position = point(*pt);
                part.rotation = std::fmod(angle(one) + 360, 360);
                for (Pad& pad : part.pads) {
                    const auto net = m_pinNet.find(part.reference + "\n" + pad.name);
                    if (net != m_pinNet.end()) pad.net = net->second;
                }
                const Node* holder = &one;
                for (const Node& ref : one.inside) if (ref.name == "patterngraphicsref") { holder = &ref; break; }
                bool named = false;
                for (const Node& attr : holder->inside) {
                    if (attr.name != "attr" || (attr.word() != "RefDes" && attr.word() != "Value") || lower(attr.of("isvisible")) == "false") continue;
                    FootprintGraphic text = textOf(attr, attr.word() == "RefDes" ? "${REFERENCE}" : "${VALUE}");
                    text.mirrored = false;
                    if (attr.word() == "Value") text.layer = DrawLayer::Fabrication;
                    else named = true;
                    part.graphics.push_back(text);
                }
                if (!named) {
                    FootprintGraphic text;
                    text.kind = FootprintGraphic::Kind::Text, text.text = "${REFERENCE}", text.layer = DrawLayer::Fabrication, text.size = fromMm(1), text.width = fromMm(0.15);
                    part.graphics.push_back(text);
                }
                m_board.footprints.push_back(part);
            } else if (one.name == "via") {
                const auto style = m_viaStyles.find(lower(one.of("viastyleref")));
                const Node* pt = one.child("pt");
                if (style == m_viaStyles.end() || !pt) {
                    m_to.note("Vias whose style is not in the file were left out.");
                    continue;
                }
                Via via;
                via.net = netCalled(one.of("netnameref")), via.position = point(*pt), via.drill = length(*style->second, "holediam");
                for (const Node& shape : style->second->inside) {
                    if (shape.name == "viashape" && shape.child("layernumref")) via.diameter = std::max(via.diameter, length(shape, "shapewidth"));
                }
                if (via.diameter > via.drill && via.drill > 0) m_board.vias.push_back(via);
            } else if (one.name == "pad") {
                Footprint part;
                part.name = "Pad", part.reference = "P" + std::to_string(m_board.footprints.size() + 1);
                Pad pad = padOf(one);
                if (pad.width <= 0) continue;
                part.position = pad.offset, pad.offset = {}, pad.net = netCalled(one.of("netnameref"));
                part.pads.push_back(pad);
                m_board.footprints.push_back(part);
            } else if (one.name == "polykeepout" || one.name == "linekeepout") {
                keepout(one, -1);
            }
        }
        for (const auto& [number, net] : m_planes) {   // a plane layer of one net: poured over the whole board
            Zone zone;
            zone.net = netCalled(net), zone.layer = m_copper[number], zone.padConnection = Zone::PadConnection::Thermal;
            m_board.zones.push_back(zone);
        }
        m_planes.clear();
    }

    void keepout(const Node& one, int layer) {
        Keepout area;
        area.layer = layer;
        const Node* outline = one.child("pcbpoly");
        area.outline = polygonOf(outline ? *outline : one);
        if (area.outline.size() >= 3) m_board.keepouts.push_back(area);
        else m_to.note("Keepouts drawn as a line were left out.");
    }

    void contents(const Node& all) {
        const int number = std::atoi(all.of("layernumref").c_str());
        const auto copper = m_copper.find(number);
        const auto drawn = m_drawn.find(number);
        for (const Node& one : all.inside) {
            const bool stroke = one.name == "line" || one.name == "arc" || one.name == "triplepointarc";
            if (number == 3) {
                if (stroke) m_to.edge(runOf(one));
                else if (one.name == "pcbpoly" || one.name == "polycutout") {
                    const Node* outline = one.child("pcbpoly");
                    const std::vector<Point> ring = polygonOf(outline ? *outline : one);
                    if (ring.size() >= 3) m_to.closed.push_back(ring);
                }
            } else if (copper != m_copper.end()) {
                const int net = netCalled(one.of("netnameref"));
                if (stroke) {
                    m_to.track(net, copper->second, runOf(one), length(one, "width"));
                } else if (one.name == "copperpour95" || one.name == "planeobj" || one.name == "pcbpoly") {
                    Zone zone;
                    zone.net = net, zone.layer = copper->second;
                    const Node* outline = one.child("pcbpoly");
                    if (!outline) outline = one.child(one.name == "planeobj" ? "planeoutline" : "pouroutline");
                    zone.outline = polygonOf(outline ? *outline : one);
                    zone.solid = one.name == "pcbpoly", zone.keepIslands = zone.solid;
                    if (!zone.solid) zone.padConnection = lower(one.of("thermaltype")) == "nothermal" ? Zone::PadConnection::Solid : Zone::PadConnection::Thermal;
                    if (const Coord spoke = length(one, "thermalwidth"); spoke > 0) zone.spokeWidth = spoke;
                    zone.clearance = length(one, "pourspacing");
                    if (zone.outline.size() >= 3) m_board.zones.push_back(zone);
                } else if (one.name == "polycutout") {
                    keepout(one, copper->second);
                    if (!m_board.keepouts.empty()) m_board.keepouts.back().tracks = m_board.keepouts.back().vias = false;
                } else if (one.name == "polykeepout" || one.name == "linekeepout") {
                    keepout(one, copper->second);
                } else if (one.name == "text") {
                    m_to.note("Texts in copper came over on the silkscreen of their side.");
                    draw(one, DrawLayer::Silkscreen, copper->second == m_board.copperLayers - 1 && copper->second > 0, m_board.drawings);
                }
            } else if (stroke || one.name == "text" || one.name == "pcbpoly") {
                draw(one, drawn == m_drawn.end() ? DrawLayer::Drawings : drawn->second.first, drawn != m_drawn.end() && drawn->second.second, m_board.drawings);
            }
        }
    }
};

}  // namespace

void importPcadBoard(const std::string& text, Board& board, KicadProjectReport* report) {
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        TextBoard into(made, told);
        Pcad pcad(asUtf8(text), into);
        pcad.read();
        into.adopt();
        into.finish();
    });
}

namespace {
enum class Kind { None, Pads, Geda, Pcad };
Kind kindOf(const std::string& text) {
    if (text.rfind("!PADS-POWERPCB", 0) == 0) return Kind::Pads;
    if (text.substr(0, 200).find("ACCEL_ASCII") != std::string::npos) return Kind::Pcad;
    const std::string head = text.substr(0, 4000);
    for (const char* mark : {"\nPCB[", "\nPCB(", "\nFileVersion["}) if (("\n" + head).find(mark) != std::string::npos) return Kind::Geda;
    return Kind::None;
}
}  // namespace

bool isTextBoard(const std::string& text) { return kindOf(text) != Kind::None; }

Board importTextBoard(const std::string& path, KicadProjectReport* report) {
    const std::string text = readTextFile(path);
    Board board;
    const std::size_t slash = path.find_last_of("/\\"), dot = path.rfind('.');
    board.name = path.substr(slash == std::string::npos ? 0 : slash + 1, dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string::npos : dot - (slash == std::string::npos ? 0 : slash + 1));
    switch (kindOf(text)) {
        case Kind::Pads: importPadsBoard(text, board, report); break;
        case Kind::Geda: importGedaBoard(text, board, report); break;
        case Kind::Pcad: importPcadBoard(text, board, report); break;
        case Kind::None: throw std::runtime_error("This is not a board of PADS, P-CAD or gEDA saved as text. PADS and P-CAD write one with File > Export or Save As, kind ASCII");
    }
    return board;
}

}  // namespace ctrleda::io
