// Schematics of DipTrace: the records in the order they stand in the file, and the sheets made from them.
#include "ctrleda/io/Diptrace.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>

#include "DiptraceFile.h"
#include "TextBoard.h"
#include "TextSheet.h"
#include "ctrleda/io/BoardFile.h"

namespace ctrleda::io {

using namespace core;
using namespace diptrace;

namespace {

struct Pin {
    int side = 0, length = 0, type = 0;   // side: 0 left, 1 up, 2 right, 3 down
    Place at;                             // where it leaves the body
    std::string name, number;
    bool named = false;
};
struct Shape {
    int kind = 0, size = 0, width = 0;
    std::string text, colour;
    std::vector<Place> points;
};
struct Part {
    int sheet = 0, index = 0;
    bool port = false;
    Place at;
    std::string name, reference, value, prefix, pattern, datasheet;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<Pin> pins;
    std::vector<Shape> shapes;
};
struct Wire {
    int sheet = 0;
    std::vector<Place> points;
};
struct Net {
    int index = 0;
    std::string name;
    std::vector<std::pair<int, int>> pins;   // part and pin
    std::vector<Wire> wires;
};
struct Note {
    int sheet = 0, quarters = 0;
    Shape shape;
};

struct File {
    explicit File(const std::string& bytes) : in(bytes, "DTSCHEM", 34) {}

    Reader in;
    std::vector<std::string> sheets;
    std::vector<Part> parts;
    std::vector<Note> notes;
    std::vector<Net> nets;
    std::vector<Wire> buses;
    bool whole = false;

    void read() {
        in.skip("Liii");
        for (int i = in.count(5); i > 0; --i) sheets.push_back(in.text()), in.skip("i");
        in.skip("iiiiibLLssbLL");
        for (int i = in.count(5); i > 0; --i) in.skip("si");
        in.skip("LLi");
        for (int i = in.count(100); i > 0; --i) parts.push_back(part());
        for (int i = in.count(30); i > 0; --i) in.skip("bbbLLiiiiisb");   // the ends of buses
        for (int i = in.count(50); i > 0; --i) notes.push_back(note());
        for (int i = in.count(30); i > 0; --i) nets.push_back(net());
        for (int i = in.count(20); i > 0; --i) bus();
        whole = true;
    }

private:
    static std::string colourOf(int r, int g, int b) {
        const char* digits = "0123456789abcdef";
        std::string made = "#";
        for (const int one : {r, g, b}) made += digits[one >> 4], made += digits[one & 15];
        return made;
    }
    Pin pin() {
        Pin made;
        in.skip("bi");
        made.side = in.whole();
        in.skip("ii");
        made.at = in.place(), made.length = in.length();
        made.name = in.text(), made.number = in.text();
        in.skip("b");
        made.named = in.byte() != 0;
        in.skip("LLLL");
        made.type = in.whole();
        in.skip("bbsbiLL");
        return made;
    }
    Shape shape() {
        Shape made;
        in.skip("bi");
        made.kind = in.whole(), made.size = in.whole();
        in.skip("bbbis");
        made.text = in.text(), made.width = in.length(), made.points = in.places();
        in.skip("bbLL");
        return made;
    }
    void pattern(Part& made) {
        for (int i = in.count(6); i > 0; --i) in.skip("ii");
        in.skip("ibbbbiiLLbLbiLLLLibLLi");
        made.pattern = in.text();
        in.skip("LLLLb");
        for (int i = in.count(5); i > 0; --i) in.skip("ssi");
        in.places();
        for (int i = in.count(40); i > 0; --i) {
            in.skip("biLLssLLLLibib");
            in.places();
            in.skip("bbbbbbLL");
        }
        for (int i = in.count(40); i > 0; --i) readDrawn(in);
        for (int i = in.count(18); i > 0; --i) in.skip("bLLLLb");
        for (int i = in.count(60); i > 0; --i) in.skip(kDimension);
        in.skip(kModel);
    }
    Part part() {
        Part made;
        in.skip("bbiii");
        made.sheet = in.whole();
        in.skip("ii");
        made.index = in.whole(), made.at = in.place();
        in.skip("LL");
        made.name = in.text(), made.reference = in.text(), made.value = in.text(), made.prefix = in.text();
        in.skip("s");
        made.port = in.whole() == 5;
        in.skip("ibiissbiiiLLLLsi");
        for (int i = in.count(5); i > 0; --i) {
            const std::string name = in.text(), value = in.text();
            in.skip("i");
            made.fields.push_back({name, value});
        }
        in.skip("iibLsi");
        for (int i = in.count(2); i > 0; --i) in.skip("s");   // a model for the simulation
        in.skip("s");
        made.datasheet = in.text();
        in.skip("bb");
        for (int i = in.count(50); i > 0; --i) made.pins.push_back(pin());
        for (int i = in.count(30); i > 0; --i) made.shapes.push_back(shape());
        pattern(made);
        return made;
    }
    Note note() {
        Note made;
        in.skip("bb");
        made.quarters = in.whole(), made.shape.kind = in.whole(), made.shape.size = in.whole();
        const int blue = in.byte(), green = in.byte(), red = in.byte();
        made.shape.colour = colourOf(red, green, blue);
        in.skip("bbbbbbi");
        made.sheet = in.whole();
        in.skip("i");
        made.shape.width = in.length();
        in.skip("s");
        made.shape.text = in.text();
        in.skip("i");
        made.shape.points = in.places();
        in.skip("iibbLL");
        return made;
    }
    void way(Wire& made) {
        for (int i = in.count(11); i > 0; --i) made.points.push_back(in.place()), in.skip("i");
    }
    Net net() {
        Net made;
        in.skip("bbbbii");
        made.index = in.whole();
        in.skip("i");
        made.name = in.text();
        in.skip("LLib");
        for (int i = in.count(6); i > 0; --i) {
            const int part = in.whole(), pin = in.whole();
            made.pins.push_back({part, pin});
        }
        for (int i = in.count(40); i > 0; --i) {
            Wire wire;
            in.skip("iiiiii");   // what it begins and ends at
            wire.sheet = in.whole();
            in.skip("iiiiib");
            way(wire);
            in.skip("bibi");
            made.wires.push_back(std::move(wire));
        }
        in.skip("bbbbb");
        return made;
    }
    void bus() {
        in.skip("bbiiiiis");
        for (int i = in.count(3); i > 0; --i) in.skip("i");
        for (int i = in.count(40); i > 0; --i) {
            Wire wire;
            in.skip("iiiiii");
            wire.sheet = in.whole();
            in.skip("iiiii");
            way(wire);
            in.skip("bi");
            buses.push_back(std::move(wire));
        }
        in.skip("b");
        for (int i = in.count(3); i > 0; --i) in.skip("i");
    }
};

Point point(Place at) { return {toCoord(at.x), toCoord(-static_cast<double>(at.y))}; }

class Maker {
public:
    Maker(const File& file, KicadProjectReport* report) : m_file(file), m_report(report) {}

    Schematic make() {
        m_pages.resize(std::max<std::size_t>(m_file.sheets.size(), 1));
        for (std::size_t i = 0; i < m_file.sheets.size(); ++i) m_pages[i].name = asUtf8(m_file.sheets[i]);
        std::vector<std::pair<int, std::string>> names;
        for (const Net& net : m_file.nets) names.push_back({net.index, asUtf8(net.name)});
        m_names = netNames(names);
        for (const Net& net : m_file.nets) for (const auto& [part, pin] : net.pins) m_netOf[{part, pin}] = m_names[net.index];
        for (const Part& one : m_file.parts) m_parts[one.index] = &one;

        std::map<std::string, int> units;
        for (const Part& one : m_file.parts) if (NamedPage* page = on(one.sheet)) part(one, *page, units[one.reference]);
        for (const Net& net : m_file.nets) wires(net);
        for (const Wire& bus : m_file.buses) if (NamedPage* page = on(bus.sheet)) for (std::size_t i = 1; i < bus.points.size(); ++i) page->wire(point(bus.points[i - 1]), point(bus.points[i]), "", true);
        for (const Note& one : m_file.notes) if (NamedPage* page = on(one.sheet)) note(one, page->sheet);

        nameNets(m_pages, automatic);
        // A net on several sheets is one by its name.
        std::map<std::string, std::set<int>> sheets;
        for (const auto& [key, name] : m_netOf) if (const auto found = m_parts.find(key.first); found != m_parts.end()) sheets[name].insert(found->second->sheet);
        for (NamedPage& page : m_pages) for (SchLabel& label : page.sheet.labels) label.global = label.global || sheets[label.net].size() > 1 || m_supplies.count(label.net) != 0;

        std::vector<std::pair<std::string, Schematic>> all;
        for (NamedPage& page : m_pages) all.push_back({page.name, std::move(page.sheet)});
        Schematic made = pagesTogether(std::move(all));
        finishSchematic(made, m_report);
        compareNets(made, m_listed, [&](const std::string& words) { note(words); });
        if (!m_file.whole) note("A part of the file could not be read and was left out.");
        return made;
    }

private:
    const File& m_file;
    KicadProjectReport* m_report;
    std::vector<NamedPage> m_pages;
    std::map<int, std::string> m_names;
    std::map<std::pair<int, int>, std::string> m_netOf;
    std::map<int, const Part*> m_parts;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_listed;
    std::set<std::string> m_said, m_supplies;

    static bool automatic(const std::string& name) { return name.rfind("Net ", 0) == 0 && name.size() > 4 && name.find_first_not_of("0123456789", 4) == std::string::npos; }
    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }
    NamedPage* on(int sheet) { return sheet >= 0 && static_cast<std::size_t>(sheet) < m_pages.size() ? &m_pages[static_cast<std::size_t>(sheet)] : nullptr; }

    // Where a wire meets the pin, from the middle of the part.
    static Place tip(const Pin& pin) {
        const int x = pin.side == 0 ? -1 : pin.side == 2 ? 1 : 0, y = pin.side == 1 ? -1 : pin.side == 3 ? 1 : 0;
        return {pin.at.x + x * pin.length, pin.at.y + y * pin.length};
    }
    static Place tip(const Part& part, const Pin& pin) {
        const Place at = tip(pin);
        return {part.at.x + at.x, part.at.y + at.y};
    }
    // "~RST~" has a line over it.
    static std::string nameOf(const std::string& name) {
        std::string made;
        const std::string all = asUtf8(name);
        for (std::size_t i = 0; i < all.size(); ++i) {
            const std::size_t end = all[i] == '~' ? all.find('~', i + 1) : std::string::npos;
            if (end == std::string::npos || end == i + 1) { made += all[i]; continue; }
            made += "~{" + all.substr(i + 1, end - i - 1) + "}", i = end;
        }
        return made;
    }
    static PinType typeOf(int type) {
        static const PinType types[] = {PinType::Unspecified, PinType::Passive, PinType::Input, PinType::Output, PinType::Bidirectional, PinType::OpenCollector,
                                        PinType::OpenCollector, PinType::Passive, PinType::Passive, PinType::TriState, PinType::PowerIn};
        return type >= 0 && type <= 10 ? types[type] : PinType::Unspecified;
    }
    static Coord heightOf(int size) { return static_cast<Coord>(std::clamp(size, 1, 500)) * 352'778; }

    static void draw(const Shape& from, std::vector<SymbolGraphic>& into, bool symbol) {
        std::vector<Point> run;
        for (const Place& one : from.points) run.push_back(point(one));
        const std::size_t before = into.size();
        const auto middle = [&] { return Point{(run[0].x + run[1].x) / 2, (run[0].y + run[1].y) / 2}; };
        if (run.size() < 2) return;
        if (from.kind == 1 || from.kind == 3) {
            for (std::size_t i = 1; i < run.size(); ++i) if (run[i - 1] != run[i]) into.push_back(lineOf(run[i - 1], run[i]));
            if (from.kind == 3 && run[0] != run[1]) {   // an arrow
                const double x = static_cast<double>(run[1].x - run[0].x), y = static_cast<double>(run[1].y - run[0].y), length = std::hypot(x, y), size = std::min(length, 1.2e6);
                const auto side = [&](double way) { return Point{run[1].x - static_cast<Coord>(size * (x + way * y / 3) / length), run[1].y - static_cast<Coord>(size * (y - way * x / 3) / length)}; };
                into.push_back(shapeOf({run[1], side(1), side(-1)}, true));
            }
        } else if (from.kind == 2 && run.size() >= 3) {
            const Coord bow = arcBow(run[0], run[2], run[1]);
            SymbolGraphic arc = lineOf(run[0], run[2]);
            if (bow != 0) arc.kind = SymbolGraphic::Kind::Arc, arc.radius = bow;
            into.push_back(arc);
        } else if (from.kind == 4 || from.kind == 5) {
            into.push_back(boxOf(run[0], run[1], from.kind == 5));
        } else if (from.kind == 6 || from.kind == 7) {
            const Coord w = std::abs(run[1].x - run[0].x), h = std::abs(run[1].y - run[0].y);
            if (std::abs(w - h) <= std::max(w, h) / 20) {
                into.push_back(circleOf(middle(), (w + h) / 4, from.kind == 7));
            } else {
                std::vector<Point> ring;
                const Coord r = std::min(w, h) / 2;
                for (int i = 0; i < 32; ++i) {
                    const double t = 2 * 3.14159265358979323846 * (i + 0.5) / 32;
                    ring.push_back({middle().x + (std::cos(t) > 0 ? 1 : -1) * (w / 2 - r) + static_cast<Coord>(static_cast<double>(r) * std::cos(t)), middle().y + (std::sin(t) > 0 ? 1 : -1) * (h / 2 - r) + static_cast<Coord>(static_cast<double>(r) * std::sin(t))});
                }
                into.push_back(shapeOf(ring, from.kind == 7));
            }
        } else if (from.kind == 8 || from.kind == 9) {
            const bool closed = from.kind == 8 || run.front() == run.back();
            while (closed && run.size() > 1 && run.front() == run.back()) run.pop_back();
            if (closed && run.size() >= 3) into.push_back(shapeOf(run, from.kind == 8));
            else for (std::size_t i = 1; i < run.size(); ++i) if (run[i - 1] != run[i]) into.push_back(lineOf(run[i - 1], run[i]));
        } else if (from.kind == 10 && symbol && !from.text.empty()) {
            SymbolGraphic text;
            text.kind = SymbolGraphic::Kind::Text, text.a = middle(), text.text = asUtf8(from.text), text.radius = heightOf(from.size) * 7 / 10;
            into.push_back(text);
        }
        for (std::size_t i = before; i < into.size(); ++i) {
            if (!symbol && from.width > 0) into[i].width = toCoord(from.width);
            if (!symbol) into[i].colour = from.colour;
        }
    }

    void part(const Part& from, NamedPage& page, int& units) {
        SchSymbol made;
        made.position = point(from.at);
        SymbolDef& symbol = made.symbol;
        symbol.name = asUtf8(from.name), symbol.prefix = asUtf8(from.prefix);
        for (std::size_t i = 0; i < from.pins.size(); ++i) {
            const Pin& one = from.pins[i];
            SymbolPin pin;
            pin.number = asUtf8(one.number), pin.name = nameOf(one.name), pin.type = typeOf(one.type);
            // Taken as a difference of places on the sheet, so that it is there to the nanometre.
            const Point end = point(tip(from, one));
            pin.at = {end.x - made.position.x, end.y - made.position.y};
            pin.angle = one.side == 0 ? 0 : one.side == 1 ? 270 : one.side == 2 ? 180 : 90;
            pin.length = toCoord(std::max(one.length, 0));
            symbol.pins.push_back(pin);
        }
        for (const Shape& one : from.shapes) draw(one, symbol.graphics, true);
        const bool names = std::any_of(from.pins.begin(), from.pins.end(), [](const Pin& pin) { return pin.named; });
        symbol.hidePinNames = !names, symbol.hidePinNumbers = !names && from.pins.size() <= 2;
        if (from.port && !from.pins.empty()) {
            // It names the net of its pin; what is written on it may be another word.
            const auto net = m_netOf.find({from.index, 0});
            const std::string name = net != m_netOf.end() ? net->second : asUtf8(from.name);
            symbol.power = true, symbol.prefix = "#PWR", symbol.pins.resize(1);
            symbol.pins[0].type = PinType::PowerIn, symbol.pins[0].name = name;
            symbol.hidePinNames = symbol.hidePinNumbers = true;
            made.reference = "#PWR" + std::to_string(++m_ports), made.value = symbol.value = symbol.name = name;
            m_supplies.insert(name);
            page.known.push_back({pinPosition(made, symbol.pins[0]), name});
            page.sheet.symbols.push_back(std::move(made));
            return;
        }
        made.reference = asUtf8(from.reference), made.value = asUtf8(from.value.empty() ? from.name : from.value);
        made.footprint = symbol.footprint = asUtf8(from.pattern);
        if (symbol.prefix.empty()) symbol.prefix = prefixOfReference(made.reference);
        made.unit = ++units;
        for (const auto& [name, value] : from.fields) if (!name.empty() && !value.empty()) made.fields[asUtf8(name)] = asUtf8(value);
        if (!from.datasheet.empty()) made.fields["datasheet"] = asUtf8(from.datasheet);
        page.sheet.symbols.push_back(std::move(made));
    }
    int m_ports = 0;

    // The nearest point of a line.
    static Point nearest(Point p, Point a, Point b) {
        const double x = static_cast<double>(b.x - a.x), y = static_cast<double>(b.y - a.y), all = x * x + y * y;
        const double t = all <= 0 ? 0 : std::clamp((static_cast<double>(p.x - a.x) * x + static_cast<double>(p.y - a.y) * y) / all, 0.0, 1.0);
        return {a.x + static_cast<Coord>(std::llround(t * x)), a.y + static_cast<Coord>(std::llround(t * y))};
    }
    static double apart(Point a, Point b) { return std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y)); }

    void wires(const Net& net) {
        const std::string& name = m_names[net.index];
        const auto pinOf = [&](int part, int pin) -> const Pin* {
            const auto found = m_parts.find(part);
            return found == m_parts.end() || pin < 0 || static_cast<std::size_t>(pin) >= found->second->pins.size() ? nullptr : &found->second->pins[static_cast<std::size_t>(pin)];
        };
        std::vector<std::vector<Point>> ways;
        for (const Wire& wire : net.wires) {
            std::vector<Point> run;
            for (const Place& one : wire.points) if (const Point p = point(one); run.empty() || run.back() != p) run.push_back(p);
            // An end lies now and then a hair beside the pin of the net it is at.
            for (int k = 0; k < 2 && !run.empty(); ++k) {
                const Point now = k == 0 ? run.front() : run.back();
                Point best = now;
                double least = 200'000;
                for (const auto& [index, number] : net.pins) {
                    const Pin* pin = pinOf(index, number);
                    if (!pin || m_parts[index]->sheet != wire.sheet) continue;
                    if (const Point end = point(tip(*m_parts[index], *pin)); apart(end, now) < least) least = apart(end, now), best = end;
                }
                if (best != now) run.insert(k == 0 ? run.begin() : run.end(), best);
            }
            ways.push_back(std::move(run));
        }
        for (std::size_t w = 0; w < ways.size(); ++w) {
            // ... or beside another wire of the net.
            for (int k = 0; k < 2 && ways[w].size() > 1; ++k) {
                const Point now = k == 0 ? ways[w].front() : ways[w].back();
                Point best = now;
                double least = 200'000;
                for (std::size_t o = 0; o < ways.size(); ++o) {
                    if (o == w || net.wires[o].sheet != net.wires[w].sheet) continue;
                    for (std::size_t i = 1; i < ways[o].size(); ++i) if (const Point p = nearest(now, ways[o][i - 1], ways[o][i]); apart(p, now) < least) least = apart(p, now), best = p;
                }
                if (best != now) ways[w].insert(k == 0 ? ways[w].begin() : ways[w].end(), best);
            }
            if (NamedPage* page = on(net.wires[w].sheet)) for (std::size_t i = 1; i < ways[w].size(); ++i) page->wire(ways[w][i - 1], ways[w][i], name);
        }
        for (const auto& [index, number] : net.pins) {
            const Pin* pin = pinOf(index, number);
            if (!pin) continue;
            const Part& part = *m_parts[index];
            if (!part.port) m_listed[name].push_back({asUtf8(part.reference), asUtf8(pin->number)});
            NamedPage* page = on(part.sheet);
            if (!page || part.port || (net.pins.size() < 2 && automatic(name))) continue;
            // A pin without a wire belongs to the net by its name.
            const Point at = point(tip(part, *pin));
            bool wired = std::any_of(page->sheet.wires.begin(), page->sheet.wires.end(), [&](const SchWire& wire) { return !wire.bus && onRun(at, wire.a, wire.b); });
            wired = wired || std::any_of(page->known.begin(), page->known.end(), [&](const auto& one) { return one.first == at; });
            wired = wired || std::any_of(page->sheet.labels.begin(), page->sheet.labels.end(), [&](const SchLabel& one) { return one.at == at; });
            if (!wired) page->sheet.labels.push_back({name, at, false});
        }
    }

    void note(const Note& from, Schematic& sheet) {
        if (from.shape.kind != 10) {
            draw(from.shape, sheet.drawings, false);
            return;
        }
        if (from.shape.text.empty() || from.shape.points.size() < 2) return;
        const Point a = point(from.shape.points[0]), b = point(from.shape.points[1]);
        sheet.texts.push_back(noteOf(asUtf8(from.shape.text), {(a.x + b.x) / 2, (a.y + b.y) / 2}, heightOf(from.shape.size), 90 * (((from.quarters % 4) + 4) % 4), 0, 0));
    }
};

}  // namespace

bool isDiptraceSchematic(const std::string& head) { return head.size() > 8 && (head[0] == 7 || head[0] == 11) && head.compare(1, 7, "DTSCHEM") == 0; }

Schematic importDiptraceSchematic(const std::string& bytes, KicadProjectReport* report) {
    if (!isDiptraceSchematic(bytes)) throw std::runtime_error("This is no schematic of DipTrace");
    File file(bytes);
    try {
        file.read();
    } catch (const Damaged&) {
        if (file.nets.empty()) throw std::runtime_error(file.in.version > 60 || file.in.version < 31 ? "This schematic was saved by a version of DipTrace that cannot be read. Save it in DipTrace 3 or 4 and import that file"
                                                                                                    : "The schematic of DipTrace cannot be read: the file is damaged");
    }
    return Maker(file, report).make();
}

Board importDiptraceProject(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    const std::string bytes = readTextFile(path);
    const bool laid = isDiptraceBoard(bytes);
    if (!laid && !isDiptraceSchematic(bytes)) throw std::runtime_error("This is no file of DipTrace");
    Board board;
    board.name = file.stem().string();
    if (laid) importDiptraceBoard(bytes, board, report);
    else board.schematic = importDiptraceSchematic(bytes, report);
    std::error_code error;
    for (const fs::directory_entry& one : fs::directory_iterator(folder, error)) {
        if (!one.is_regular_file(error) || lowerCase(one.path().stem().string()) != lowerCase(file.stem().string()) || lowerCase(one.path().extension().string()) != (laid ? ".dch" : ".dip")) continue;
        try {
            const std::string other = readTextFile(one.path().string());
            if (laid && isDiptraceSchematic(other)) {
                board.schematic = importDiptraceSchematic(other, report);
            } else if (!laid && isDiptraceBoard(other)) {
                Board made;
                made.name = board.name;
                importDiptraceBoard(other, made, report);
                made.schematic = std::move(board.schematic);
                board = std::move(made);
            }
        } catch (const std::exception& trouble) {
            if (report) report->notes.push_back("The file beside it could not be read: " + one.path().filename().string() + ": " + trouble.what());
        }
        break;
    }
    return board;
}

}  // namespace ctrleda::io
