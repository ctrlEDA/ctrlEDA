// Boards of gEDA pcb: "Name[ values ] ( contents )". Values between square brackets without a unit are in hundredths of
// a mil, between round ones in mils; y runs down.

#include <cctype>
#include <cstdlib>
#include <map>
#include <numeric>
#include <stdexcept>

#include "TextBoard.h"
#include "ctrleda/core/Geometry.h"
#include "ctrleda/io/TextBoards.h"

namespace ctrleda::io {

using namespace core;

namespace {

struct Item {
    std::string name;
    std::vector<std::string> words;   // as written, texts without their quotes
    std::vector<Item> inside;
    double unit = 254;                // nanometres of a bare number
};

class Reader {
public:
    explicit Reader(const std::string& text) : m_text(text) {}
    std::vector<Item> all() {
        std::vector<Item> items = list(0);
        if (m_at < m_text.size()) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
        return items;
    }

private:
    const std::string& m_text;
    std::size_t m_at = 0;

    void skip() {
        while (m_at < m_text.size()) {
            const char c = m_text[m_at];
            if (std::isspace(static_cast<unsigned char>(c)) || c == ',') ++m_at;
            else if (c == '#') while (m_at < m_text.size() && m_text[m_at] != '\n') ++m_at;
            else break;
        }
    }
    std::string word() {
        std::string made;
        const char quote = m_text[m_at];
        if (quote == '\'') {   // one character: 'a', '(', also a backslash or a quote, escaped or not
            if (m_at + 2 >= m_text.size()) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
            made = m_text[++m_at];
            if (made == "\\" && m_text[m_at + 1] == '\'' && m_at + 2 < m_text.size() && m_text[m_at + 2] == '\'') made = m_text[++m_at];
            if (m_text[++m_at] == '\'') ++m_at;
            return made;
        }
        if (quote == '"') {
            ++m_at;
            while (m_at < m_text.size() && m_text[m_at] != quote) {
                if (m_text[m_at] == '\\' && m_at + 1 < m_text.size()) ++m_at;
                made += m_text[m_at++];
            }
            if (m_at >= m_text.size()) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
            ++m_at;
            return made;
        }
        while (m_at < m_text.size() && !std::isspace(static_cast<unsigned char>(m_text[m_at])) && std::string("[]()\",").find(m_text[m_at]) == std::string::npos) made += m_text[m_at++];
        return made;
    }
    std::vector<std::string> values(char end) {
        std::vector<std::string> made;
        for (skip(); m_at < m_text.size() && m_text[m_at] != end; skip()) {
            const std::size_t before = m_at;
            made.push_back(word());
            if (m_at == before) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
        }
        if (m_at >= m_text.size()) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
        ++m_at;
        return made;
    }
    // The contents of round brackets, or of the file; a point "[x y]" is an item without a name.
    std::vector<Item> list(int depth) {
        if (depth > 8) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
        std::vector<Item> items;
        for (skip(); m_at < m_text.size() && m_text[m_at] != ')'; skip()) {
            Item item;
            if (m_text[m_at] != '[' && m_text[m_at] != '(') item.name = word();
            skip();
            const char open = m_at < m_text.size() ? m_text[m_at] : ' ';
            if (open == '(' && item.name.empty()) {
                ++m_at;
                item.words = values(')'), item.unit = 25400;
                items.push_back(std::move(item));
                continue;
            }
            if (open != '[' && open != '(') throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
            ++m_at;
            item.unit = open == '[' ? 254 : 25400;
            item.words = values(open == '[' ? ']' : ')');
            skip();
            if (m_at < m_text.size() && m_text[m_at] == '(' && !item.name.empty()) {
                ++m_at;
                item.inside = list(depth + 1);
                if (m_at >= m_text.size()) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
                ++m_at;
            }
            items.push_back(std::move(item));
        }
        return items;
    }
};

double nanometres(const Item& item, std::size_t i) {
    if (i >= item.words.size()) return 0;
    char* end = nullptr;
    const double value = std::strtod(item.words[i].c_str(), &end);
    const std::string unit = end;
    const double nm = value * (unit.empty() ? item.unit : unit == "mil" ? 25400 : unit == "mm" ? 1e6 : unit == "in" ? 25.4e6 : unit == "um" ? 1e3 : unit == "nm" ? 1 : unit == "cmil" ? 254 : item.unit);
    if (!(std::abs(nm) < 1e13)) throw std::runtime_error("The board of gEDA cannot be read: the file is damaged");
    return nm;
}
Coord length(const Item& item, std::size_t i) { return static_cast<Coord>(std::llround(nanometres(item, i))); }
Point at(const Item& item, std::size_t i) { return {length(item, i), -length(item, i + 1)}; }
double number(const Item& item, std::size_t i) { return i < item.words.size() ? std::strtod(item.words[i].c_str(), nullptr) : 0; }
std::string word(const Item& item, std::size_t i) { return i < item.words.size() ? item.words[i] : std::string(); }
bool flag(const Item& item, const std::string& name) {
    if (item.words.empty()) return false;
    const std::string all = "," + item.words.back() + ",";
    return all.find("," + name + ",") != std::string::npos;
}
// The layers (1, 2 ...) on which a pin is joined to the pour round it: "thermal(0X,2S)".
std::vector<int> thermals(const Item& item) {
    std::vector<int> layers;
    if (item.words.empty()) return layers;
    const std::string& flags = item.words.back();
    std::size_t from = flags.find("thermal(");
    if (from == std::string::npos) return layers;
    for (from += 8; from < flags.size() && flags[from] != ')';) {
        const std::size_t end = flags.find_first_of(",)", from);
        layers.push_back(std::atoi(flags.c_str() + from) + 1);
        if (end == std::string::npos || flags[end] == ')') break;
        from = end + 1;
    }
    return layers;
}

double between(Point a, Point b, Point c, Point d) {
    const auto far = [](Point p, Point s, Point e) {
        const double dx = static_cast<double>(e.x - s.x), dy = static_cast<double>(e.y - s.y), all = dx * dx + dy * dy;
        const double t = all <= 0 ? 0 : std::clamp((static_cast<double>(p.x - s.x) * dx + static_cast<double>(p.y - s.y) * dy) / all, 0.0, 1.0);
        return std::hypot(static_cast<double>(p.x - s.x) - t * dx, static_cast<double>(p.y - s.y) - t * dy);
    };
    const auto side = [](Point p, Point q, Point r) { return static_cast<double>(q.x - p.x) * static_cast<double>(r.y - p.y) - static_cast<double>(q.y - p.y) * static_cast<double>(r.x - p.x); };
    if (side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0) return 0;
    return std::min({far(a, c, d), far(b, c, d), far(c, a, b), far(d, a, b)});
}

// A piece of copper as gEDA has it: a stroke, on one layer or on all. Its net comes from the pins it touches.
struct Copper {
    Point a, b;
    double half = 0;
    int layer = -1;   // -1: all
    int net = 0;
};

void readGeda(const std::string& text, TextBoard& to) {
    Board& board = to.board;
    const std::vector<Item> items = Reader(text).all();
    const Item* head = nullptr;
    for (const Item& item : items) if (item.name == "PCB") head = &item;
    if (!head) throw std::runtime_error("This is no board and no schematic of PADS, P-CAD or gEDA saved as text. PADS and P-CAD write one with File > Export or Save As, kind ASCII");

    // Layers: a group of them makes one copper layer; the group with "c" is the front, with "s" the back.
    std::map<int, std::string> names;
    int last = 0;
    for (const Item& item : items) if (item.name == "Layer") names[std::atoi(word(item, 0).c_str())] = word(item, 1), last = std::max(last, std::atoi(word(item, 0).c_str()));
    const auto called = [&](int layer, std::initializer_list<const char*> which) {
        std::string name = names[layer];
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return std::any_of(which.begin(), which.end(), [&](const char* one) { return name == one; });
    };
    // The last two are the silkscreen: the back, then the front.
    const bool silk = last >= 3 && called(last, {"silk"}) && called(last - 1, {"silk"});
    const int backSilk = silk ? last - 1 : 0, frontSilk = silk ? last : 0, copperCount = silk ? last - 2 : last;
    std::map<int, int> groupOf;
    int front = -1, back = -1, groups = 0;
    for (const Item& item : items) {
        if (item.name != "Groups") continue;
        std::string all;
        for (const std::string& one : item.words) all += (all.empty() ? "" : ",") + one;
        std::size_t from = 0;
        while (from <= all.size()) {
            const std::size_t end = std::min(all.find(':', from), all.size());
            const std::string group = all.substr(from, end - from) + ",";
            for (std::size_t a = 0, b; (b = group.find(',', a)) != std::string::npos; a = b + 1) {
                const std::string one = group.substr(a, b - a);
                if (one == "c" || one == "t") front = groups;
                else if (one == "s" || one == "b") back = groups;
                else if (!one.empty()) groupOf[std::atoi(one.c_str())] = groups;
            }
            ++groups;
            from = end + 1;
        }
    }
    if (front < 0) front = groupOf.count(1) ? groupOf[1] : 0;
    if (back < 0) back = groupOf.count(2) ? groupOf[2] : 1;
    const auto isOutline = [&](int layer) { return called(layer, {"outline", "route"}); };
    std::set<int> innerUsed;
    for (const Item& item : items) {
        const int layer = item.name == "Layer" ? std::atoi(word(item, 0).c_str()) : 0;
        if (layer < 1 || layer > copperCount || isOutline(layer) || !groupOf.count(layer) || groupOf[layer] == front || groupOf[layer] == back) continue;
        if (std::any_of(item.inside.begin(), item.inside.end(), [](const Item& one) { return one.name != "Attribute"; })) innerUsed.insert(groupOf[layer]);
    }
    std::map<int, int> copper{{front, 0}};
    for (int group : innerUsed) { const int index = static_cast<int>(copper.size()); copper[group] = index; }
    board.copperLayers = static_cast<int>(copper.size()) + 1;
    copper[back] = board.copperLayers - 1;
    const auto layerIndex = [&](int layer) {
        if (layer < 1 || layer > copperCount || isOutline(layer) || !groupOf.count(layer)) return -1;
        const auto found = copper.find(groupOf[layer]);
        return found == copper.end() ? -1 : found->second;
    };

    for (const Item& item : items) {
        if (item.name != "DRC" || item.words.size() < 3) continue;
        // clearance, overlap, width of copper, width of silkscreen, drill, ring
        Rules& r = board.rules;
        const auto set = [&](Coord& into, std::size_t i) { if (const Coord value = length(item, i); value > 0) into = value; };
        set(r.clearance, 0), set(r.minTrackWidth, 2), set(r.minViaDrill, 4), set(r.minHole, 4), set(r.minAnnularRing, 5);
        r.trackWidth = std::max(r.trackWidth, r.minTrackWidth), r.minViaDiameter = r.minViaDrill + 2 * r.minAnnularRing;
    }

    std::map<std::string, int> netOf;   // "R1-2"
    for (const Item& item : items) {
        if (item.name != "NetList") continue;
        for (const Item& net : item.inside) {
            if (net.name != "Net") continue;
            const int index = board.addNet(word(net, 0));
            for (const Item& pin : net.inside) if (pin.name == "Connect") netOf[word(pin, 0)] = index;
        }
    }

    // The netlist calls a pin by its number, or by its name ("Q1-G").
    const auto netFor = [&](const std::string& part, const std::string& number, const std::string& name) {
        const auto found = netOf.find(part + "-" + number);
        return found != netOf.end() || name.empty() ? found : netOf.find(part + "-" + name);
    };
    std::vector<Copper> strokes;
    struct Joined { Point at; int layer; std::size_t stroke; };
    std::vector<Joined> joined;   // pins joined to the pour of a layer
    const auto toPours = [&](const Item& item, Point p) { for (int layer : thermals(item)) if (const int index = layerIndex(layer); index >= 0) joined.push_back({p, index, strokes.size() - 1}); };

    for (const Item& item : items) {
        if (item.name != "Element") continue;
        // The oldest files have fewer values: without the flags, then without the value.
        const std::size_t count = item.words.size();
        const std::size_t first = count >= 11 ? 4 : count >= 9 ? 3 : 2;
        Footprint part;
        part.name = word(item, count >= 9 ? 1 : 0);
        part.reference = word(item, count >= 9 ? 2 : 1);
        part.value = count >= 11 ? word(item, 3) : std::string();
        const bool bottom = count >= 9 && (word(item, 0) + ",").find("onsolder") != std::string::npos;
        part.side = bottom ? Side::Back : Side::Front;
        part.locked = count >= 9 && word(item, 0).find("lock") != std::string::npos;
        const Point mark = count >= 11 ? at(item, first) : Point{};
        part.position = mark;
        const auto local = [&](Point p) { return Point{bottom ? -p.x : p.x, p.y}; };
        for (const Item& one : item.inside) {
            if (one.name == "Pin") {
                // x y thickness [clearance mask] drill "name" "number" flags
                const bool full = one.words.size() >= 9;
                Pad pad;
                pad.name = word(one, full ? 7 : one.words.size() >= 2 ? one.words.size() - 2 : 0);
                const Point p = at(one, 0);
                pad.offset = local(p);
                pad.width = pad.height = length(one, 2);
                pad.drill = length(one, full ? 5 : 3);
                pad.type = flag(one, "hole") || pad.width <= pad.drill ? PadType::Mechanical : PadType::ThroughHole;
                if (pad.type == PadType::Mechanical) pad.width = pad.height = pad.drill;
                pad.shape = flag(one, "square") && pad.type == PadType::ThroughHole ? PadShape::Rect : PadShape::Circle;
                if (flag(one, "octagon") && pad.type == PadType::ThroughHole) {
                    pad.shape = PadShape::Polygon;
                    const double c = static_cast<double>(pad.width) / 2, d = c * std::tan(3.14159265358979323846 / 8);
                    for (const auto& [x, y] : {std::pair{c, -d}, {c, d}, {d, c}, {-d, c}, {-c, d}, {-c, -d}, {-d, -c}, {d, -c}}) pad.outline.push_back({static_cast<Coord>(std::llround(x)), static_cast<Coord>(std::llround(y))});
                }
                if (full && length(one, 4) > 0) pad.maskExpansion = (length(one, 4) - pad.width) / 2;
                const auto net = netFor(part.reference, pad.name, word(one, full ? 6 : 0));
                if (net != netOf.end() && pad.type != PadType::Mechanical) pad.net = net->second;
                part.pads.push_back(pad);
                if (pad.type != PadType::Mechanical) {
                    const Point on{mark.x + p.x, mark.y + p.y};
                    strokes.push_back({on, on, static_cast<double>(pad.width) / 2, -1, pad.net});
                    toPours(one, on);
                }
            } else if (one.name == "Pad") {
                // x1 y1 x2 y2 thickness [clearance mask] "name" "number" flags: a stroke with square or round ends
                const bool full = one.words.size() >= 10;
                const Point a = at(one, 0), b = at(one, 2);
                const Coord thick = length(one, 4);
                Pad pad;
                pad.name = word(one, full ? 8 : one.words.size() >= 2 ? one.words.size() - 2 : 0);
                pad.offset = local({(a.x + b.x) / 2, (a.y + b.y) / 2});
                const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
                pad.width = static_cast<Coord>(std::llround(std::hypot(dx, dy))) + thick;
                pad.height = thick;
                pad.rotation = dx == 0 && dy == 0 ? 0 : std::fmod(std::atan2(dy, bottom ? -dx : dx) * 180 / 3.14159265358979323846 + 360, 180);
                pad.shape = flag(one, "square") ? PadShape::Rect : pad.width == pad.height ? PadShape::Circle : PadShape::Oval;
                const bool far = flag(one, "onsolder");
                pad.opposite = far != bottom;
                pad.noPaste = flag(one, "nopaste");
                if (full && length(one, 6) > 0) pad.maskExpansion = (length(one, 6) - thick) / 2;
                const auto net = netFor(part.reference, pad.name, word(one, full ? 7 : 0));
                if (net != netOf.end()) pad.net = net->second;
                if (thick <= 0) continue;
                part.pads.push_back(pad);
                strokes.push_back({{mark.x + a.x, mark.y + a.y}, {mark.x + b.x, mark.y + b.y}, static_cast<double>(thick) / 2, far ? board.copperLayers - 1 : 0, pad.net});
            } else if (one.name == "ElementLine") {
                FootprintGraphic line;
                line.a = local(at(one, 0)), line.b = local(at(one, 2)), line.width = std::max<Coord>(length(one, 4), fromMm(0.05));
                part.graphics.push_back(line);
            } else if (one.name == "ElementArc") {
                // x y width height start sweep thickness; the angle begins at the left and runs with the clock on y down
                const Point c = at(one, 0);
                const double rx = nanometres(one, 2), ry = nanometres(one, 3), start = number(one, 4), sweep = number(one, 5);
                Point before;
                const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(sweep) / 15)), 1, 48);
                for (int i = 0; i <= steps; ++i) {
                    const double t = (start + sweep * i / steps) * 3.14159265358979323846 / 180;
                    const Point p = local({c.x - static_cast<Coord>(std::llround(rx * std::cos(t))), c.y - static_cast<Coord>(std::llround(ry * std::sin(t)))});
                    if (i > 0) {
                        FootprintGraphic line;
                        line.a = before, line.b = p, line.width = std::max<Coord>(length(one, 6), fromMm(0.05));
                        part.graphics.push_back(line);
                    }
                    before = p;
                }
            } else if (one.name == "Attribute") {
                if (!word(one, 1).empty() && word(one, 1) != "unknown") part.fields[word(one, 0)] = word(one, 1);
            }
        }
        FootprintGraphic name;
        name.kind = FootprintGraphic::Kind::Text, name.text = "${REFERENCE}";
        if (count >= 11) {
            name.a = local(at(item, first + 2));
            name.rotation = 90 * number(item, first + 4) * (bottom ? -1 : 1);
            name.size = static_cast<Coord>(std::llround(std::max(20.0, number(item, first + 5)) / 100 * fromMm(1.016)));
        } else {
            name.size = fromMm(1);
        }
        name.width = name.size / 7, name.align = -1, name.valign = 1;
        part.graphics.push_back(name);
        board.footprints.push_back(part);
    }

    struct Laid { std::size_t stroke; bool via; std::size_t index; };
    std::vector<Laid> laid;
    for (const Item& item : items) {
        if (item.name == "Via") {
            // x y thickness [clearance mask] drill "name" flags
            const Point p = at(item, 0);
            const Coord size = length(item, 2), drill = length(item, item.words.size() >= 8 ? 5 : 3);
            if (size <= drill || flag(item, "hole")) {
                Footprint hole;
                hole.name = "Hole", hole.position = p, hole.reference = "H" + std::to_string(board.footprints.size() + 1);
                Pad pad;
                pad.type = PadType::Mechanical, pad.shape = PadShape::Circle, pad.drill = pad.width = pad.height = drill;
                hole.pads.push_back(pad);
                board.footprints.push_back(hole);
                continue;
            }
            strokes.push_back({p, p, static_cast<double>(size) / 2, -1, 0});
            toPours(item, p);
            Via via;
            via.position = p, via.diameter = size, via.drill = drill;
            laid.push_back({strokes.size() - 1, true, board.vias.size()});
            board.vias.push_back(via);
        }
        if (item.name != "Layer") continue;
        const int number_ = std::atoi(word(item, 0).c_str()), layer = layerIndex(number_);
        const bool outline = number_ <= copperCount && isOutline(number_), drawn = number_ == frontSilk || number_ == backSilk;
        for (const Item& one : item.inside) {
            std::vector<Point> run;
            Coord width = 0;
            if (one.name == "Line") {
                run = {at(one, 0), at(one, 2)}, width = length(one, 4);
            } else if (one.name == "Arc") {
                const Point c = at(one, 0);
                const double rx = nanometres(one, 2), ry = nanometres(one, 3), start = number(one, one.words.size() >= 9 ? 6 : 5), sweep = number(one, one.words.size() >= 9 ? 7 : 6);
                width = length(one, 4);
                const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(sweep) / 7.5)), 1, 48);
                for (int i = 0; i <= steps; ++i) {
                    const double t = (start + sweep * i / steps) * 3.14159265358979323846 / 180;
                    run.push_back({c.x - static_cast<Coord>(std::llround(rx * std::cos(t))), c.y - static_cast<Coord>(std::llround(ry * std::sin(t)))});
                }
            } else if (one.name == "Text") {
                if (!drawn && layer < 0) continue;
                if (!drawn) to.note("Texts in copper came over on the silkscreen of their side.");
                FootprintGraphic words;
                words.kind = FootprintGraphic::Kind::Text;
                words.a = at(one, 0), words.rotation = 90 * number(one, 2), words.text = word(one, 4);
                words.size = static_cast<Coord>(std::llround(std::max(20.0, number(one, 3)) / 100 * fromMm(1.016)));
                words.width = words.size / 7, words.align = -1, words.valign = 1;
                words.back = drawn ? number_ == backSilk : layer == board.copperLayers - 1;
                board.drawings.push_back(words);
                continue;
            }
            if (outline) {
                to.edge(run);
            } else if (drawn) {
                for (std::size_t i = 1; i < run.size(); ++i) {
                    FootprintGraphic line;
                    line.a = run[i - 1], line.b = run[i], line.width = std::max<Coord>(width, fromMm(0.05)), line.back = number_ == backSilk;
                    board.drawings.push_back(line);
                }
            } else if (layer >= 0) {
                const std::size_t before = board.tracks.size();
                to.track(0, layer, run, width);
                for (std::size_t i = before; i < board.tracks.size(); ++i) {
                    const Track& t = board.tracks[i];
                    strokes.push_back({t.a, t.b, static_cast<double>(t.width) / 2, layer, 0});
                    laid.push_back({strokes.size() - 1, false, i});
                    if (!flag(one, "clearline")) joined.push_back({t.a, layer, strokes.size() - 1});
                }
            }
        }
    }

    // What touches is one net. Swept from left to right, so that only what lies near is compared.
    std::vector<std::size_t> parent(strokes.size());
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    const auto root = [&](std::size_t i) { while (parent[i] != i) i = parent[i] = parent[parent[i]]; return i; };
    // Two pieces become one, unless each has a net of its own already: then it is the netlist that is believed.
    std::vector<int> netAt(strokes.size());
    for (std::size_t i = 0; i < strokes.size(); ++i) netAt[i] = strokes[i].net;
    bool two = false;
    const auto join = [&](std::size_t a, std::size_t b) {
        a = root(a), b = root(b);
        if (a == b) return;
        if (netAt[a] > 0 && netAt[b] > 0 && netAt[a] != netAt[b]) { two = true; return; }
        parent[a] = b;
        netAt[b] = std::max(netAt[a], netAt[b]);
    };
    std::vector<std::size_t> order = parent;
    const auto left = [&](std::size_t i) { return static_cast<double>(std::min(strokes[i].a.x, strokes[i].b.x)) - strokes[i].half; };
    const auto right = [&](std::size_t i) { return static_cast<double>(std::max(strokes[i].a.x, strokes[i].b.x)) + strokes[i].half; };
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return left(a) < left(b); });
    std::vector<std::size_t> open;
    for (std::size_t i : order) {
        open.erase(std::remove_if(open.begin(), open.end(), [&](std::size_t k) { return right(k) < left(i); }), open.end());
        for (std::size_t k : open) {
            const Copper& p = strokes[i];
            const Copper& q = strokes[k];
            if (p.layer >= 0 && q.layer >= 0 && p.layer != q.layer) continue;
            if (root(i) != root(k) && between(p.a, p.b, q.a, q.b) < p.half + q.half) join(i, k);
        }
        open.push_back(i);
    }

    // Poured areas, each joined to the pins and tracks that say so.
    std::vector<std::vector<std::size_t>> held;
    for (const Item& item : items) {
        const int layer = item.name == "Layer" ? layerIndex(std::atoi(word(item, 0).c_str())) : -1;
        if (layer < 0) continue;
        for (const Item& one : item.inside) {
            if (one.name != "Polygon") continue;
            Zone zone;
            zone.layer = layer, zone.padConnection = Zone::PadConnection::Thermal, zone.minWidth = fromMm(0.2);
            for (const Item& corner : one.inside) {
                if (corner.name.empty()) zone.outline.push_back(at(corner, 0));
                else if (corner.name == "Hole") {
                    Keepout hole;
                    hole.layer = layer, hole.tracks = false, hole.vias = false;
                    for (const Item& p : corner.inside) hole.outline.push_back(at(p, 0));
                    if (hole.outline.size() >= 3) board.keepouts.push_back(hole);
                }
            }
            if (zone.outline.size() < 3) continue;
            std::vector<std::size_t> touching;
            for (const Joined& pin : joined) {
                if (pin.layer == layer && insidePolygon({static_cast<double>(pin.at.x), static_cast<double>(pin.at.y)}, zone.outline)) touching.push_back(pin.stroke);
            }
            for (std::size_t i = 1; i < touching.size(); ++i) join(touching[i], touching[0]);
            zone.solid = !flag(one, "clearpoly");
            board.zones.push_back(zone);
            held.push_back(touching);
        }
    }
    if (two) to.note("Copper that joins two nets of the netlist got one of them.");
    for (const Laid& one : laid) {
        const int net = netAt[root(one.stroke)];
        if (one.via) board.vias[one.index].net = net;
        else board.tracks[one.index].net = net;
    }
    for (std::size_t i = 0; i < held.size(); ++i) {
        if (held[i].empty()) continue;
        board.zones[board.zones.size() - held.size() + i].net = netAt[root(held[i][0])];
    }
    if (std::any_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return zone.net == 0; })) to.note("A pour that no pin says it is joined to came over without a net.");

    if (to.edges.empty()) {
        const Coord x = length(*head, 1), y = -length(*head, 2);
        if (x > 0 && y < 0) to.closed.push_back({{0, y}, {x, y}, {x, 0}, {0, 0}}), to.note("The board has no layer called outline: its size stands for it.");
    }
}

}  // namespace

void importGedaBoard(const std::string& text, Board& board, KicadProjectReport* report) {
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        TextBoard into(made, told);
        readGeda(asUtf8(text), into);
        into.adopt();
        into.finish();
    });
}

}  // namespace ctrleda::io
