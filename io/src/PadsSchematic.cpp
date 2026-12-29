// Schematics of PADS Logic saved as ASCII (.txt, .asc): sections between stars, a line for each thing, coordinates in
// mils with Y up.

#include <algorithm>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

#include "PadsBinary.h"
#include "TextBoard.h"
#include "TextSheet.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/TextSchematics.h"

namespace ctrleda::io {

using namespace core;

namespace {

constexpr double kMil = 25'400;

// The code page of Windows for central Europe, from 0x80 on.
std::string fromCentralEurope(const std::string& text) {
    static const int codes[128] = {
        0x20AC, 0x81, 0x201A, 0x83, 0x201E, 0x2026, 0x2020, 0x2021, 0x88, 0x2030, 0x160, 0x2039, 0x15A, 0x164, 0x17D, 0x179,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x98, 0x2122, 0x161, 0x203A, 0x15B, 0x165, 0x17E, 0x17A,
        0xA0, 0x2C7, 0x2D8, 0x141, 0xA4, 0x104, 0xA6, 0xA7, 0xA8, 0xA9, 0x15E, 0xAB, 0xAC, 0xAD, 0xAE, 0x17B,
        0xB0, 0xB1, 0x2DB, 0x142, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0x105, 0x15F, 0xBB, 0x13D, 0x2DD, 0x13E, 0x17C,
        0x154, 0xC1, 0xC2, 0x102, 0xC4, 0x139, 0x106, 0xC7, 0x10C, 0xC9, 0x118, 0xCB, 0x11A, 0xCD, 0xCE, 0x10E,
        0x110, 0x143, 0x147, 0xD3, 0xD4, 0x150, 0xD6, 0xD7, 0x158, 0x16E, 0xDA, 0x170, 0xDC, 0xDD, 0x162, 0xDF,
        0x155, 0xE1, 0xE2, 0x103, 0xE4, 0x13A, 0x107, 0xE7, 0x10D, 0xE9, 0x119, 0xEB, 0x11B, 0xED, 0xEE, 0x10F,
        0x111, 0x144, 0x148, 0xF3, 0xF4, 0x151, 0xF6, 0xF7, 0x159, 0x16F, 0xFA, 0x171, 0xFC, 0xFD, 0x163, 0x2D9};
    std::string made;
    for (const char one : text) {
        const unsigned char c = static_cast<unsigned char>(one);
        const int code = c < 0x80 ? c : codes[c - 0x80];
        if (code < 0x80) made += static_cast<char>(code);
        else if (code < 0x800) made += static_cast<char>(0xC0 | (code >> 6)), made += static_cast<char>(0x80 | (code & 0x3F));
        else made += static_cast<char>(0xE0 | (code >> 12)), made += static_cast<char>(0x80 | ((code >> 6) & 0x3F)), made += static_cast<char>(0x80 | (code & 0x3F));
    }
    return made;
}

std::vector<std::string> wordsOf(const std::string& line) {
    std::istringstream in(line);
    std::vector<std::string> words;
    for (std::string word; in >> word;) words.push_back(word);
    return words;
}
bool isNumber(const std::string& word) {
    char* end = nullptr;
    const double value = std::strtod(word.c_str(), &end);
    return !word.empty() && *end == 0 && std::isfinite(value) && std::abs(value) < 1e9;
}
double numberAt(const std::vector<std::string>& words, std::size_t i) { return i < words.size() && isNumber(words[i]) ? std::atof(words[i].c_str()) : 0; }
bool startsWithNumbers(const std::string& line, std::size_t count) {
    const std::vector<std::string> words = wordsOf(line);
    if (words.size() < count) return false;
    for (std::size_t i = 0; i < count; ++i) if (!isNumber(words[i])) return false;
    return true;
}
Coord mils(double value) { return checkedCoord(value * kMil); }
Point pointAt(const std::vector<std::string>& words, std::size_t i) { return {mils(numberAt(words, i)), mils(numberAt(words, i + 1))}; }

// PADS turns first and mirrors then: 1 left to right, 2 upside down.
Point turned(Point p, int angle, int mirror) {
    for (int k = 0; k < angle / 90; ++k) p = {-p.y, p.x};
    if (mirror & 1) p.x = -p.x;
    if (mirror & 2) p.y = -p.y;
    return p;
}
int quarter(double angle) { return angle == 1 ? 90 : angle == 2 ? 180 : angle == 3 ? 270 : ((static_cast<int>(std::lround(angle / 90)) * 90) % 360 + 360) % 360; }

struct DecalPin {
    Point at;
    int angle = 0, side = 0, flags = 0;
    std::string decal;
};
struct Decal {
    std::string name;
    std::vector<SymbolGraphic> drawing;
    std::vector<DecalPin> pins;
    int code = 0;   // the parts that use it repeat it
};
struct Gate {
    std::vector<std::string> decals;
    struct Pin { std::string number, name; char type = 'U'; };
    std::vector<Pin> pins;
    bool connector = false;   // each of its pins is placed by itself
};
struct PartType {
    std::string name, category;
    std::vector<Gate> gates;
    std::vector<std::pair<std::string, char>> variants;           // of the signs for supplies and other sheets
    std::vector<std::pair<std::string, std::string>> supplies;   // pin, net: joined without being drawn
};

SymbolGraphic moved(SymbolGraphic one, Point by, int angle, int mirror) {
    const auto go = [&](Point& p) { p = turned(p, angle, mirror), p.x += by.x, p.y += by.y; };
    go(one.a), go(one.b);
    for (Point& p : one.points) go(p);
    if (one.kind == SymbolGraphic::Kind::Arc && (mirror == 1 || mirror == 2)) one.radius = -one.radius;
    return one;
}

class Reader {
public:
    Reader(const std::string& text, KicadProjectReport* report) : m_report(report) {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            m_lines.push_back(line);
        }
        m_pulsonix = !m_lines.empty() && m_lines[0].find("PULSONIX") != std::string::npos;
    }

    Schematic read() {
        std::string section;
        for (m_at = 1; m_at < m_lines.size();) {
            const std::string& line = m_lines[m_at];
            if (marker(line)) {
                section = line.substr(1, line.find('*', 1) - 1);
                if (section == "SHT") sheet(line);
                if (section == "SIGNAL") { signal(); section = "CONNECTION"; continue; }
                if (section == "END") break;
                ++m_at;
                continue;
            }
            if (line.empty()) { ++m_at; continue; }
            if (section == "CAEDECAL") decal();
            else if (section == "PARTTYPE") partType();
            else if (section == "PART") part();
            else if (section == "LINES") lines();
            else if (section == "TEXT") text(page().sheet, {}, false);
            else if (section == "BUSSES") bus();
            else if (section == "OFFPAGE REFS") offPage();
            else if (section == "TIEDOTS") m_dots.push_back({m_page, pointAt(wordsOf(line), 1)}), m_places[wordsOf(line)[0]] = m_dots.back().second, ++m_at;
            else if (section == "FIELDS") field(line), ++m_at;
            else ++m_at;
        }
        if (m_pages.empty()) page();
        for (const auto& [p, at] : m_dots) if (m_pages[p].sheet.wires.size()) m_pages[p].dot(at);
        for (NamedPage& one : m_pages) one.sheet.sheet = m_info;
        for (NamedPage& one : m_pages) for (SchSymbol& symbol : one.sheet.symbols) if (m_bare.count(symbol.reference)) box(symbol);
        // Pins with a net that no wire shows.
        for (NamedPage& one : m_pages) hiddenNets(one);
        // "$$$1234", from Pulsonix "$1234": names the program gave by itself.
        const auto automatic = [](const std::string& net) { return net.size() > 1 && net[0] == '$' && net.find_first_not_of("0123456789", net.find_first_not_of('$')) == std::string::npos; };
        nameNets(m_pages, automatic);
        for (NamedPage& one : m_pages) for (SchLabel& label : one.sheet.labels) if (automatic(label.net)) label.net = "N" + label.net.substr(label.net.find_first_not_of('$'));
        std::vector<std::pair<std::string, Schematic>> all;
        for (NamedPage& one : m_pages) all.push_back({one.name, std::move(one.sheet)});
        Schematic made = pagesTogether(std::move(all));
        finishSchematic(made, m_report);
        compareNets(made, m_nets, [&](const std::string& words) { note(words); });
        return made;
    }

private:
    KicadProjectReport* m_report;
    std::set<std::string> m_said;
    std::vector<std::string> m_lines;
    std::size_t m_at = 0;
    std::vector<NamedPage> m_pages;
    std::size_t m_page = 0;
    SheetInfo m_info;
    std::map<std::string, Decal> m_decals;
    std::map<std::string, PartType> m_types;
    std::vector<std::pair<std::size_t, Point>> m_dots;
    std::map<std::string, Point> m_places;   // of the dots and signs: "@@@D3", "@@@O7"
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_nets;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_supplies;   // of a reference
    std::set<std::string> m_bare;   // parts without a drawing
    int m_powers = 0;
    bool m_pulsonix = false;

    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }
    static bool marker(const std::string& line) {
        return line.size() > 2 && line[0] == '*' && std::isupper(static_cast<unsigned char>(line[1])) && line.find('*', 1) != std::string::npos;
    }
    NamedPage& page() {
        if (m_pages.empty()) m_pages.push_back({}), m_page = 0;
        return m_pages[m_page];
    }
    void sheet(const std::string& line) {
        const std::vector<std::string> words = wordsOf(line.substr(line.find('*', 1) + 1));
        NamedPage one;
        if (words.size() > 1 && words[1] != "$$$NONE") one.name = words[1];
        if (words.size() > 2 && numberAt(words, 2) > 0) note("Sheets in sheets of PADS came over as pages beside each other.");
        m_pages.push_back(std::move(one));
        m_page = m_pages.size() - 1;
    }
    void field(const std::string& line) {
        if (line[0] != '"') return;
        const std::size_t end = line.find('"', 1);
        if (end == std::string::npos) return;
        const std::string key = lowerCase(line.substr(1, end - 1));
        const std::size_t from = line.find_first_not_of(" \t", end + 1);
        const std::string value = from == std::string::npos ? "" : line.substr(from);
        if (value.empty()) return;
        if (key == "title" || key == "dwg. name") m_info.title = value;
        else if (key == "company name") m_info.company = value;
        else if (key == "revision" || key == "rev:" || key == "rev") m_info.revision = value;
        else if (key == "drawing number" || key == "dwg. no.") m_info.number = value;
        else if (key == "drawn by") m_info.author = value;
        else if (key == "drawn date") m_info.date = value;
    }

    // "OPEN 2 10 255" and its points; one with an arc has its start and sweep in tenths of a degree and the box of its circle.
    bool piece(std::vector<SymbolGraphic>& into) {
        const std::vector<std::string> head = wordsOf(m_lines[m_at]);
        const std::string kind = head.empty() ? "" : head[0];
        if (kind != "OPEN" && kind != "CLOSED" && kind != "CIRCLE" && kind != "COPCLS" && kind != "COPOPN" && kind != "COPCIR") return false;
        ++m_at;
        const std::size_t count = static_cast<std::size_t>(std::clamp(numberAt(head, 1), 0.0, 1e6));
        const int style = head.size() > 3 ? static_cast<int>(numberAt(head, 3)) : 255;
        std::vector<Point> run;
        std::vector<SymbolGraphic> made;
        const bool filled = kind == "COPCLS" || kind == "COPCIR";
        bool bent = false;
        std::optional<std::vector<std::string>> arc;
        for (std::size_t i = 0; i < count && m_at < m_lines.size() && !m_lines[m_at].empty() && !marker(m_lines[m_at]) && startsWithNumbers(m_lines[m_at], 2); ++i, ++m_at) {
            const std::vector<std::string> words = wordsOf(m_lines[m_at]);
            const Point p = pointAt(words, 0);
            if (arc && !run.empty()) {
                const Point low = pointAt(*arc, 4), high = pointAt(*arc, 6), centre{(low.x + high.x) / 2, (low.y + high.y) / 2};
                SymbolGraphic bow = arcOf(centre, static_cast<double>(high.x - low.x) / 2, numberAt(*arc, 2) / 10, numberAt(*arc, 3) / 10);
                bow.a = run.back(), bow.b = p, bent = true;
                for (Point corner : arcPoints(bow.a, bow.b, bow.radius)) if (run.back() != corner) run.push_back(corner);
                if (!(bow.a == bow.b)) made.push_back(bow);
                arc.reset();
            } else {
                if (!run.empty() && run.back() != p) made.push_back(lineOf(run.back(), p));
                run.push_back(p);
            }
            if (words.size() >= 8) arc = words;
        }
        if (kind == "CIRCLE" || kind == "COPCIR") {
            if (run.size() < 2) return true;
            made = {circleOf({(run[0].x + run[1].x) / 2, (run[0].y + run[1].y) / 2}, static_cast<Coord>(std::hypot(static_cast<double>(run[1].x - run[0].x), static_cast<double>(run[1].y - run[0].y)) / 2), filled)};
        } else if (filled || (kind == "CLOSED" && !bent)) {
            while (run.size() > 1 && run.front() == run.back()) run.pop_back();
            if (run.size() >= 3) made = {shapeOf(run, filled)};
        }
        for (SymbolGraphic& one : made) {
            one.stroke = style == 255 || style <= 0 ? SymbolGraphic::Stroke::Solid : SymbolGraphic::Stroke::Dashed;
            into.push_back(one);
        }
        return true;
    }

    // A text: its place, angle, justification and size, then the words on a line of their own.
    void text(Schematic& into, Point origin, bool symbol, std::vector<SymbolGraphic>* drawing = nullptr) {
        const std::vector<std::string> head = wordsOf(m_lines[m_at]);
        if (!startsWithNumbers(m_lines[m_at], 5)) { ++m_at; return; }
        ++m_at;
        std::string words;
        if (m_at < m_lines.size() && !marker(m_lines[m_at])) words = m_lines[m_at++];
        if (words.empty()) return;
        const Point p = pointAt(head, 0), at{p.x + origin.x, p.y + origin.y};
        const int code = static_cast<int>(numberAt(head, 3)), row = code >= 8 ? 2 : code >= 2 ? 1 : 0, across = code - (row == 2 ? 8 : row == 1 ? 2 : 0);
        const Coord size = std::clamp<Coord>(mils(numberAt(head, 4)) * 9 / 10, 300'000, 100'000'000);
        const SchText made = noteOf(words, at, size, quarter(numberAt(head, 2)), across == 0 ? -1 : across == 1 ? 1 : 0, row == 0 ? -1 : row == 1 ? 1 : 0);
        if (!symbol) { into.texts.push_back(made); return; }
        const auto [low, high] = noteRoom(made);
        SymbolGraphic word;
        word.kind = SymbolGraphic::Kind::Text, word.text = words, word.radius = size * 3 / 4, word.a = {(low.x + high.x) / 2, (low.y + high.y) / 2};
        if (drawing) drawing->push_back(word);
    }

    void lines() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at]);
        if (head.size() < 4 || head[1] != "LINES") { ++m_at; return; }
        ++m_at;
        // The frame of the sheet (SIZEA, SIZEB...) is drawn by ctrlEDA.
        const bool frame = head[0].rfind("SIZE", 0) == 0;
        if (frame) note("The frames of the sheets were left out: the frame of ctrlEDA is used.");
        const Point origin = pointAt(head, 2);
        std::vector<SymbolGraphic> drawing;
        Schematic aside;
        while (m_at < m_lines.size() && !marker(m_lines[m_at])) {
            const std::vector<std::string> next = wordsOf(m_lines[m_at]);
            if (next.size() >= 4 && next[1] == "LINES") break;
            if (piece(drawing)) continue;
            if (startsWithNumbers(m_lines[m_at], 5)) text(frame ? aside : page().sheet, origin, false);
            else ++m_at;
        }
        if (!frame) for (const SymbolGraphic& one : drawing) page().sheet.drawings.push_back(moved(one, origin, 0, 0));
    }

    void decal() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at++]);
        if (head.size() < 13) return;
        Decal made;
        made.name = head[0], made.code = static_cast<int>(numberAt(head, 11));
        const int attributes = static_cast<int>(numberAt(head, 7)), pieces = static_cast<int>(numberAt(head, 8)), pins = static_cast<int>(numberAt(head, 10));
        if (m_at < m_lines.size() && m_lines[m_at].rfind("TIMESTAMP", 0) == 0) ++m_at;
        // Two lines name the fonts, where there are some; what is drawn begins with a word and numbers, a pin with T and numbers.
        const auto drawn = [&] {
            const std::string& line = m_lines[m_at];
            const std::size_t gap = line.find(' ');
            return startsWithNumbers(line, 4) || (line[0] == 'T' && startsWithNumbers(line.substr(1), 4)) || (line[0] != '"' && gap != std::string::npos && startsWithNumbers(line.substr(gap), 3));
        };
        for (int i = 0; i < 2 && m_at < m_lines.size() && !m_lines[m_at].empty() && !drawn(); ++i) ++m_at;
        for (int i = 0; i < attributes && m_at + 1 < m_lines.size() && startsWithNumbers(m_lines[m_at], 5); ++i) m_at += 2;
        for (int i = 0; i < pieces && m_at < m_lines.size(); ++i) if (!piece(made.drawing)) break;
        // Words of the drawing, up to the pins.
        Schematic none;
        while (m_at < m_lines.size() && startsWithNumbers(m_lines[m_at], 5)) text(none, {}, true, &made.drawing);
        for (int i = 0; i < pins && m_at < m_lines.size() && m_lines[m_at].size() > 1 && m_lines[m_at][0] == 'T'; ++i) {
            const std::vector<std::string> t = wordsOf(m_lines[m_at++].substr(1));
            DecalPin pin;
            pin.at = pointAt(t, 0), pin.angle = quarter(numberAt(t, 2)), pin.side = static_cast<int>(numberAt(t, 3));
            if (t.size() > 12) pin.decal = t[12];
            if (m_at < m_lines.size() && m_lines[m_at].size() > 1 && m_lines[m_at][0] == 'P') pin.flags = static_cast<int>(numberAt(wordsOf(m_lines[m_at++].substr(1)), 8));
            made.pins.push_back(pin);
        }
        m_decals[made.name] = std::move(made);
    }

    void partType() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at++]);
        PartType made;
        made.name = head[0], made.category = head.size() > 1 ? head[1] : "";
        const bool sign = made.name[0] == '$';
        while (m_at < m_lines.size() && !m_lines[m_at].empty() && !marker(m_lines[m_at])) {
            const std::vector<std::string> words = wordsOf(m_lines[m_at]);
            if (words.empty()) break;
            const std::string& key = words[0];
            if (key == "GATE" || key == "CONN") {
                Gate gate;
                gate.connector = key == "CONN";
                const int decals = static_cast<int>(numberAt(words, 1)), pins = static_cast<int>(numberAt(words, 2));
                ++m_at;
                for (int i = 0; i < decals && m_at < m_lines.size() && !m_lines[m_at].empty(); ++i) gate.decals.push_back(wordsOf(m_lines[m_at++])[0]);
                for (int i = 0; i < pins && m_at < m_lines.size() && !m_lines[m_at].empty(); ++i) {
                    const std::vector<std::string> pin = wordsOf(m_lines[m_at++]);
                    gate.pins.push_back({pin[0], pin.size() > 3 ? pin[3] : "", pin.size() > 2 ? pin[2][0] : 'U'});
                }
                made.gates.push_back(gate);
            } else if (key.rfind("G:", 0) == 0) {
                Gate gate;
                std::string one;
                for (const char c : key.substr(2) + ":") if (c == ':') { if (!one.empty()) gate.decals.push_back(one); one.clear(); } else one += c;
                const std::size_t pins = static_cast<std::size_t>(std::clamp(numberAt(words, 2), 0.0, 1e5));
                ++m_at;
                while (gate.pins.size() < pins && m_at < m_lines.size() && !m_lines[m_at].empty() && !marker(m_lines[m_at]) && m_lines[m_at].rfind("G:", 0) != 0 && m_lines[m_at].rfind("SIGPIN", 0) != 0) {
                    for (const std::string& token : wordsOf(m_lines[m_at])) {   // "1.0.U.Vcc"
                        std::vector<std::string> parts(1);
                        for (const char c : token) if (c == '.' && parts.size() < 4) parts.emplace_back(); else parts.back() += c;
                        gate.pins.push_back({parts[0], parts.size() > 3 ? parts[3] : "", parts.size() > 2 && !parts[2].empty() ? parts[2][0] : 'U'});
                    }
                    ++m_at;
                }
                if (sign && !gate.decals.empty()) made.variants.push_back({gate.decals[0], gate.pins.empty() ? 'U' : gate.pins[0].type});
                made.gates.push_back(gate);
            } else if (key == "SIGPIN") {
                std::string pin = words.size() > 1 ? words[1] : "", net = words.size() > 2 ? words[2] : "";
                if (const std::size_t dot = pin.find('.'); dot != std::string::npos) {   // "1.50.GND"
                    const std::size_t second = pin.find('.', dot + 1);
                    if (second != std::string::npos) net = pin.substr(second + 1);
                    pin = pin.substr(0, dot);
                }
                if (!sign && !pin.empty() && !net.empty() && net != "NC") made.supplies.push_back({pin, net});
                ++m_at;
            } else if (sign && (key == "OFF" || key == "GND" || key == "PWR") && words.size() == 2) {
                ++m_at;
                for (int i = 0; i < static_cast<int>(numberAt(words, 1)) && m_at < m_lines.size() && !m_lines[m_at].empty(); ++i) {
                    const std::vector<std::string> one = wordsOf(m_lines[m_at++]);
                    made.variants.push_back({one[0], one.size() > 1 ? one[1][0] : 'U'});
                }
            } else ++m_at;
        }
        m_types[made.name] = std::move(made);
    }

    static PinType pinTypeOf(char type) {
        switch (type) {
            case 'S': return PinType::Output;       // source
            case 'B': return PinType::Bidirectional;
            case 'C': return PinType::OpenCollector;
            case 'T': return PinType::TriState;
            case 'L': return PinType::Input;        // load
            case 'Z': return PinType::Passive;      // terminator
            case 'P': case 'G': return PinType::PowerIn;
            default: return PinType::Unspecified;
        }
    }

    SymbolDef symbolOf(const Decal& decal, const Gate* gate) const {
        SymbolDef made;
        made.name = decal.name, made.graphics = decal.drawing;
        bool names = false;
        for (std::size_t i = 0; i < decal.pins.size(); ++i) {
            const DecalPin& from = decal.pins[i];
            SymbolPin pin;
            pin.at = from.at, pin.number = std::to_string(i + 1);
            if (gate && i < gate->pins.size()) {
                pin.number = gate->pins[i].number, pin.type = pinTypeOf(gate->pins[i].type);
                if (!(from.flags & 128)) pin.name = gate->pins[i].name;
            }
            names = names || !pin.name.empty();
            // The sign of the pin (PIN, PINB with a ring, PCLK with a clock...): its first line is the pin itself.
            Point end{};
            const auto sign = m_decals.find(from.decal);
            if (sign != m_decals.end()) {
                bool first = true;
                for (const SymbolGraphic& one : sign->second.drawing) {
                    if (first && one.kind == SymbolGraphic::Kind::Line && (one.a == Point{} || one.b == Point{}) && (one.a.x == one.b.x || one.a.y == one.b.y)) {
                        end = one.a == Point{} ? one.b : one.a, first = false;
                        continue;
                    }
                    made.graphics.push_back(moved(one, from.at, from.angle, from.side));
                }
            }
            end = turned(end, from.angle, from.side);
            pin.length = std::max(std::abs(end.x), std::abs(end.y));
            pin.angle = pin.length == 0 ? (from.side & 1 ? 180 : 0) : end.x > 0 ? 0 : end.x < 0 ? 180 : end.y > 0 ? 90 : 270;
            made.pins.push_back(pin);
        }
        made.hidePinNames = !names;
        return made;
    }

    void place(SchSymbol& placed, Point at, int angle, int mirror) const {
        // Ours are mirrored first and turned then.
        placed.position = at, placed.mirror = mirror == 1 || mirror == 2;
        placed.rotation = mirror == 0 ? angle : mirror == 3 ? (angle + 180) % 360 : mirror == 1 ? (360 - angle) % 360 : (540 - angle) % 360;
    }

    void part() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at++]);
        if (head.size() < 6 || isNumber(head[0])) return;
        // "REF NET $PWR_SYMS x y angle mirror variant": a supply placed as a part.
        if (!isNumber(head[2])) {
            if (head.size() >= 7) supplyOrPort(head[1], head[2], pointAt(head, 3), quarter(numberAt(head, 5)), static_cast<int>(numberAt(head, 6)) & 3, static_cast<int>(numberAt(head, 7)), "");
            skipPart();
            return;
        }
        std::string reference = head[0];
        const auto type = m_types.find(head[1]);
        if (type == m_types.end() || (type->second.gates.empty() && type->second.variants.empty())) {
            note("Parts whose part type is not in the file were left out.");
            skipPart();
            return;
        }
        const PartType& def = type->second;
        // U3-B: the second gate; J2-7 of a connector: its pin 7.
        std::size_t gate = 0;
        int unit = 1;
        std::string single;
        if (const std::size_t dash = reference.find_last_of("-."); dash != std::string::npos && dash > 0 && dash + 1 < reference.size()) {
            const std::string suffix = reference.substr(dash + 1);
            if (def.gates.size() > 1 && suffix.size() == 1 && std::isalpha(static_cast<unsigned char>(suffix[0]))) {
                gate = static_cast<std::size_t>(std::toupper(static_cast<unsigned char>(suffix[0])) - 'A'), unit = static_cast<int>(gate) + 1;
                reference = reference.substr(0, dash);
            } else if ((def.category == "CN" || def.category == "CON" || (!def.gates.empty() && def.gates[0].connector)) && isNumber(suffix)) {
                single = suffix, reference = reference.substr(0, dash);
            }
        }
        if (gate >= def.gates.size()) gate = 0;
        const Gate* own = def.gates.empty() ? nullptr : &def.gates[gate];
        const std::size_t variant = head.size() >= 3 ? static_cast<std::size_t>(std::max(0.0, numberAt(head, head.size() - 2))) : 0;
        std::string drawn = own && !own->decals.empty() ? own->decals[variant < own->decals.size() ? variant : 0] : def.variants.empty() ? "" : def.variants[variant < def.variants.size() ? variant : 0].first;
        auto decal = m_decals.find(drawn);
        // The last number says what of the part is not shown: 1 its reference, 2 its type, 8 the names of its pins, 16 their
        // numbers. Pulsonix names one drawing of a part and places another of its kind (RESB-H, RESB-V): the number says which.
        const int code = static_cast<int>(numberAt(head, head.size() - 1));
        if (own && (decal == m_decals.end() || (m_pulsonix && decal->second.code != code))) {
            const std::string kind = drawn.substr(0, drawn.find_first_of("-_"));
            for (auto one = m_decals.begin(); one != m_decals.end(); ++one) {
                if (one->second.code == code && one->second.pins.size() == own->pins.size() && one->first.substr(0, one->first.find_first_of("-_")) == kind) { decal = one; break; }
            }
        }
        SchSymbol placed;
        if (decal != m_decals.end()) placed.symbol = symbolOf(decal->second, own);
        else m_bare.insert(reference), note("The drawing of some parts is not in the file; a box with the pins its wires go to stands in for it: " + drawn);
        if (!single.empty() && !placed.symbol.pins.empty()) {
            placed.symbol.pins.resize(1), placed.symbol.pins[0].number = single, placed.symbol.pins[0].name.clear();
            if (own) for (const Gate::Pin& pin : own->pins) if (pin.number == single) placed.symbol.pins[0].name = pin.name, placed.symbol.pins[0].type = pinTypeOf(pin.type);
        }
        const std::string typeName = def.name;
        placed.symbol.units = single.empty() ? static_cast<int>(std::max<std::size_t>(1, def.gates.size())) : 1;
        placed.unit = unit, placed.reference = reference, placed.symbol.prefix = prefixOfReference(reference);
        placed.value = typeName;
        const int mirror = static_cast<int>(numberAt(head, 5)) & 3;
        place(placed, pointAt(head, 2), quarter(numberAt(head, 4)), mirror);
        if (m_bare.count(reference)) place(placed, pointAt(head, 2), 0, 0);

        // Two lines with fonts, the places of the attributes, then their values.
        const int attributes = static_cast<int>(numberAt(head, 10));
        for (int i = 0; i < 2 && m_at < m_lines.size() && !m_lines[m_at].empty() && !startsWithNumbers(m_lines[m_at], 5); ++i) {
            if (m_lines[m_at][0] == '"' && m_lines[m_at].find('"', 1) + 1 < m_lines[m_at].size()) break;   // a value already
            ++m_at;
        }
        struct Shown { std::string name; std::vector<std::string> words; };
        std::vector<Shown> shown;
        for (int i = 0; i < attributes && m_at + 1 < m_lines.size() && startsWithNumbers(m_lines[m_at], 5); ++i, m_at += 2) shown.push_back({m_lines[m_at + 1], wordsOf(m_lines[m_at])});
        std::string value;
        while (m_at < m_lines.size() && !m_lines[m_at].empty() && !marker(m_lines[m_at])) {
            const std::string& line = m_lines[m_at++];
            const std::size_t end = line[0] == '"' ? line.find('"', 1) : std::string::npos;
            if (end == std::string::npos) continue;
            const std::string name = line.substr(1, end - 1), key = lowerCase(name);
            const std::size_t from = line.find_first_not_of(" \t", end + 1);
            const std::string said = from == std::string::npos ? "" : line.substr(from);
            if (said.empty()) continue;
            if (key == "value" || (key == "value1" && value.empty())) value = said;
            else if (key == "pcb decal" || key == "<footprint name>") placed.footprint = said;
            else placed.fields[key == "part number" || key == "manufacturer part number" || key == "herstellernummer" ? "mpn" : key == "hersteller" ? "manufacturer" : key] = said;
        }
        if (!value.empty()) placed.value = value, placed.fields["part type"] = typeName;
        placed.symbol.name = typeName, placed.symbol.footprint = placed.footprint;
        const SymbolTexts usual = symbolTexts(placed);
        const auto stand = [&](const Shown& one, const std::string& words, Point otherwise, Point& shift, bool& hidden) {
            hidden = (static_cast<int>(numberAt(one.words, 6)) & 8) != 0;
            if (hidden || quarter(numberAt(one.words, 2)) % 180 == 90) return;
            Point p = pointAt(one.words, 0);
            const int code = static_cast<int>(numberAt(one.words, 3)), row = code >= 8 ? 2 : code >= 2 ? 1 : 0, across = code - (row == 2 ? 8 : row == 1 ? 2 : 0);
            int align = across == 0 ? -1 : across == 1 ? 1 : 0;
            if (mirror & 1) p.x = -p.x, align = -align;
            if (mirror & 2) p.y = -p.y;
            const Coord height = mils(numberAt(one.words, 4)) * 7 / 10;
            p.y -= row == 1 ? height : row == 2 ? height / 2 : 0;
            shift = shiftOfText({placed.position.x + p.x, placed.position.y + p.y}, align, words, otherwise, usual.centred);
        };
        bool valued = false;
        for (const Shown& one : shown) {
            const std::string key = lowerCase(one.name);
            if (key == "ref-des") stand(one, referenceText(placed), usual.reference, placed.referenceShift, placed.hideReference);
            else if (key == (value.empty() ? "part-type" : "value")) stand(one, placed.value, usual.value, placed.valueShift, placed.hideValue), valued = true;
        }
        if (code & 1) placed.hideReference = true;
        if ((code & 2) && (!valued || value.empty())) placed.hideValue = true;
        placed.symbol.hidePinNames = placed.symbol.hidePinNames || (code & 8) != 0;
        placed.symbol.hidePinNumbers = (code & 16) != 0;
        if (!valued && !value.empty() && !(code & 2)) for (const Shown& one : shown) if (lowerCase(one.name) == "part-type") stand(one, placed.value, usual.value, placed.valueShift, placed.hideValue);
        if (!def.supplies.empty()) m_supplies[reference] = def.supplies;
        page().sheet.symbols.push_back(placed);
    }
    void skipPart() {
        while (m_at < m_lines.size() && !m_lines[m_at].empty() && !marker(m_lines[m_at])) ++m_at;
    }

    void bus() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at++]);
        if (head.size() < 3 || head[0].rfind("@@@", 0) != 0) return;
        const std::size_t count = static_cast<std::size_t>(std::clamp(numberAt(head, 2), 0.0, 1e5));
        std::vector<Point> run;
        while (run.size() < count && m_at < m_lines.size() && startsWithNumbers(m_lines[m_at], 2)) run.push_back(pointAt(wordsOf(m_lines[m_at++]), 0));
        for (std::size_t i = 1; i < run.size(); ++i) page().wire(run[i - 1], run[i], "", true);
        if (!run.empty()) page().sheet.texts.push_back(noteOf(head[1], run[0], 1'800'000, 0, -1, -1));
    }

    void offPage() {
        const std::vector<std::string> head = wordsOf(m_lines[m_at++]);
        if (head.size() < 5 || head[0].rfind("@@@O", 0) != 0) return;
        m_places[head[0]] = pointAt(head, 3);
        if (head[2].rfind("@@@B", 0) == 0) return;   // where a wire goes into a bus
        supplyOrPort(head[1], head[2], pointAt(head, 3), quarter(numberAt(head, 5)), static_cast<int>(numberAt(head, 6)) & 3, static_cast<int>(numberAt(head, 7)), head[0]);
    }
    void supplyOrPort(const std::string& net, const std::string& library, Point at, int angle, int mirror, int variant, const std::string&) {
        const bool ground = library == "$GND_SYMS", power = library == "$PWR_SYMS";
        const auto type = m_types.find(library);
        std::string drawn;
        char kind = 'U';
        if (type != m_types.end() && !type->second.variants.empty()) {
            const std::size_t which = variant >= 0 && static_cast<std::size_t>(variant) < type->second.variants.size() ? static_cast<std::size_t>(variant) : 0;
            drawn = type->second.variants[which].first, kind = type->second.variants[which].second;
        }
        page().known.push_back({at, net});
        if (!ground && !power) {
            page().sheet.labels.push_back({net, at, true, false, kind == 'S' ? LabelShape::Input : kind == 'L' ? LabelShape::Output : LabelShape::Bidirectional});
            return;
        }
        SchSymbol placed;
        const auto decal = m_decals.find(drawn);
        if (decal != m_decals.end() && !decal->second.pins.empty()) {
            placed.symbol = symbolOf(decal->second, nullptr);
            placed.symbol.pins.resize(1);
            place(placed, at, angle, mirror);
        } else {
            placed.symbol = builtinSymbols().at(ground ? "GND" : "PWR");
            place(placed, at, angle, mirror);
        }
        placed.symbol.power = true, placed.symbol.prefix = "#PWR", placed.symbol.pins[0].type = PinType::PowerIn, placed.symbol.pins[0].name.clear();
        placed.reference = "#PWR" + std::to_string(++m_powers), placed.hideReference = true, placed.value = net;
        page().sheet.symbols.push_back(placed);
    }

    // "*SIGNAL* name", then for each wire what it joins ("U1.3", "@@@D4" a dot, "@@@O2" a sign) and its corners.
    void signal() {
        const std::string& line = m_lines[m_at++];
        const std::vector<std::string> head = wordsOf(line.substr(line.find('*', 1) + 1));
        const std::string net = head.empty() ? "" : head[0];
        std::set<std::pair<std::string, std::string>> pins;
        while (m_at < m_lines.size() && !marker(m_lines[m_at])) {
            const std::vector<std::string> words = wordsOf(m_lines[m_at++]);
            if (words.size() < 3 || !isNumber(words[2])) continue;
            const std::size_t count = static_cast<std::size_t>(std::clamp(numberAt(words, 2), 0.0, 1e6));
            std::vector<Point> run;
            while (run.size() < count && m_at < m_lines.size() && startsWithNumbers(m_lines[m_at], 2)) run.push_back(pointAt(wordsOf(m_lines[m_at++]), 0));
            // Files of Pulsonix round the ends of wires by themselves: an end goes where what it joins stands.
            const auto settle = [&](std::size_t end, Point at) {
                if (run.size() < 2) return;
                Point& p = end == 0 ? run.front() : run.back();
                if (p != at && std::max(std::abs(p.x - at.x), std::abs(p.y - at.y)) <= mils(10)) p = at;
            };
            for (std::size_t end = 0; end < 2; ++end) {
                const std::size_t dot = words[end].rfind('.');
                if (words[end].rfind("@@@", 0) == 0 || dot == std::string::npos) {
                    if (const auto place = m_places.find(words[end]); place != m_places.end()) settle(end, place->second);
                    continue;
                }
                std::string reference = words[end].substr(0, dot);
                if (const std::size_t dash = reference.rfind('-'); dash != std::string::npos && dash + 2 == reference.size() && std::isalpha(static_cast<unsigned char>(reference.back())) && std::none_of(page().sheet.symbols.begin(), page().sheet.symbols.end(), [&](const SchSymbol& one) { return one.reference == reference; })) reference = reference.substr(0, dash);
                // "1,2,3": one pin for several pads. The part type writes its number without the commas, ctrlEDA in brackets.
                std::string number = words[end].substr(dot + 1);
                if (number.find(',') != std::string::npos) {
                    std::string plain;
                    for (const char c : number) if (c != ',') plain += c;
                    for (SchSymbol& symbol : page().sheet.symbols)
                        if (symbol.reference == reference) for (SymbolPin& pin : symbol.symbol.pins) if (pin.number == plain || pin.number == number) pin.number = "[" + number + "]";
                    number = "[" + number + "]";
                }
                pins.insert({reference, number});
                for (SchSymbol& symbol : page().sheet.symbols) {
                    if (symbol.reference != reference) continue;
                    if (m_bare.count(reference) && run.size() > 1 && std::none_of(symbol.symbol.pins.begin(), symbol.symbol.pins.end(), [&](const SymbolPin& pin) { return pin.number == number; })) {
                        const Point at = end == 0 ? run.front() : run.back();
                        SymbolPin pin;
                        pin.number = number, pin.length = 0, pin.at = {at.x - symbol.position.x, at.y - symbol.position.y};
                        symbol.symbol.pins.push_back(pin);
                    }
                    // The other drawing of its kind may count its pins the other way: the ends of the wires say which is which.
                    if (run.size() > 1) {
                        const Point at = end == 0 ? run.front() : run.back();
                        SymbolPin *called = nullptr, *there = nullptr;
                        for (SymbolPin& pin : symbol.symbol.pins) {
                            const Point p = pinPosition(symbol, pin);
                            if (pin.number == number) called = &pin;
                            if (std::max(std::abs(p.x - at.x), std::abs(p.y - at.y)) <= mils(10)) there = &pin;
                        }
                        if (called && there && called != there) std::swap(called->number, there->number), std::swap(called->name, there->name), std::swap(called->type, there->type);
                    }
                    for (const SymbolPin& pin : symbol.symbol.pins) if (pin.number == number) settle(end, pinPosition(symbol, pin));
                }
            }
            for (std::size_t i = 1; i < run.size(); ++i) page().wire(run[i - 1], run[i], net);
        }
        std::vector<std::pair<std::string, std::string>>& all = m_nets[net];
        for (const auto& pin : pins) if (std::find(all.begin(), all.end(), pin) == all.end()) all.push_back(pin);
    }

    // The box between the pins of a part without a drawing.
    static void box(SchSymbol& symbol) {
        std::vector<SymbolPin>& pins = symbol.symbol.pins;
        if (pins.empty()) return;
        Point low = pins[0].at, high = low;
        for (const SymbolPin& pin : pins) low = {std::min(low.x, pin.at.x), std::min(low.y, pin.at.y)}, high = {std::max(high.x, pin.at.x), std::max(high.y, pin.at.y)};
        const bool across = high.x - low.x >= high.y - low.y;
        const Coord length = std::min<Coord>((across ? high.x - low.x : high.y - low.y) / 4, kSchematicGrid);
        if (across) low = {low.x + length, low.y - kSchematicGrid / 2}, high = {high.x - length, high.y + kSchematicGrid / 2};
        else low = {low.x - kSchematicGrid / 2, low.y + length}, high = {high.x + kSchematicGrid / 2, high.y - length};
        for (SymbolPin& pin : pins) {
            pin.length = length;
            pin.angle = across ? (pin.at.x <= low.x ? 0 : 180) : pin.at.y <= low.y ? 90 : 270;
        }
        if (length > 0) symbol.symbol.graphics.push_back(boxOf(low, high));
    }

    // SIGPIN: a pin on a net without being drawn; it is added under the first unit of its part.
    void hiddenNets(NamedPage& page) {
        for (SchSymbol& symbol : page.sheet.symbols) {
            const auto found = m_supplies.find(symbol.reference);
            if (found == m_supplies.end()) continue;
            Coord left = 0, low = 0;
            for (const SymbolPin& pin : symbol.symbol.pins) left = std::min(left, pin.at.x), low = std::min(low, pin.at.y);
            for (const SymbolGraphic& one : symbol.symbol.graphics) for (Point p : graphicCorners(one)) left = std::min(left, p.x), low = std::min(low, p.y);
            Point next{(left / kSchematicGrid) * kSchematicGrid, (low / kSchematicGrid - 3) * kSchematicGrid};
            for (const auto& [number, net] : found->second) {
                if (std::any_of(symbol.symbol.pins.begin(), symbol.symbol.pins.end(), [&](const SymbolPin& pin) { return pin.number == number; })) continue;
                SymbolPin pin;
                pin.number = number, pin.name = net, pin.at = next, pin.angle = 90, pin.type = PinType::PowerIn;
                next.x += 2 * kSchematicGrid;
                symbol.symbol.pins.push_back(pin);
                page.sheet.labels.push_back({net, pinPosition(symbol, pin), true});
                m_nets[net].push_back({symbol.reference, number});
            }
            m_supplies.erase(found);
        }
    }
};

}  // namespace

bool isPadsSchematic(const std::string& text) { return isPadsBinarySchematic(text) || text.rfind("*PADS-LOGIC", 0) == 0 || text.rfind("*PADS-POWERLOGIC", 0) == 0 || text.rfind("*POWERLOGIC", 0) == 0; }

Schematic importPadsSchematic(const std::string& text, KicadProjectReport* report) {
    if (!isPadsSchematic(text)) throw std::runtime_error("This is no schematic of PADS Logic saved as ASCII");
    if (isPadsBinarySchematic(text)) return Reader(asUtf8(padsSchematicAsText(text)), report).read();
    const bool central = text.substr(0, 100).find("CP1250") != std::string::npos;
    return Reader(central ? fromCentralEurope(text) : asUtf8(text), report).read();
}

}  // namespace ctrleda::io
