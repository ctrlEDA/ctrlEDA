// Schematics of gEDA gschem and Lepton EDA: a line for each thing, a letter first, coordinates in mils with Y up;
// what belongs to a thing follows it between { and }, a symbol kept in the file between [ and ].

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>

#include "GedaSymbols.h"
#include "TextBoard.h"
#include "TextSheet.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/TextSchematics.h"

namespace ctrleda::io {

using namespace core;

namespace {

constexpr double kMil = 25'400;

struct Thing {
    char kind = 0;
    std::vector<double> numbers;
    std::string word;                 // the symbol of a component, the lines of a text, the file of a picture
    std::string data;                 // of a picture kept in the file
    std::vector<std::string> path;    // the lines of a path
    std::vector<Thing> attached;      // the texts between { and }
    std::vector<Thing> inside;        // the symbol between [ and ]
    double number(std::size_t i) const { return i < numbers.size() ? numbers[i] : 0; }
};

// "\_CS\_" has a line above it, "\\" is a backslash.
std::string withOverbars(const std::string& text) {
    std::string made;
    bool open = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size() || (text[i + 1] != '_' && text[i + 1] != '\\')) { made += text[i]; continue; }
        if (text[++i] == '\\') { made += '\\'; continue; }
        if (!open && text.find("\\_", i + 1) == std::string::npos) { made += "\\_"; continue; }
        made += open ? "}" : "~{";
        open = !open;
    }
    return made;
}

class Reader {
public:
    explicit Reader(const std::string& text) {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            m_lines.push_back(line);
        }
    }
    std::vector<Thing> all(char end = 0, int depth = 0) {
        std::vector<Thing> made;
        if (depth > 20) throw std::runtime_error("The schematic of gEDA cannot be read: the file is damaged");
        while (m_at < m_lines.size()) {
            const std::string line = m_lines[m_at++];
            if (line.empty() || line[0] == '#') continue;
            const char kind = line[0];
            if (kind == end && end) return made;
            if (kind == '{' || kind == '[') {
                std::vector<Thing> held = all(kind == '{' ? '}' : ']', depth + 1);
                if (!made.empty()) (kind == '{' ? made.back().attached : made.back().inside) = std::move(held);
                continue;
            }
            Thing thing;
            thing.kind = kind;
            std::istringstream words(line.substr(1));
            for (std::string word; words >> word;) {
                char* stop = nullptr;
                const double value = std::strtod(word.c_str(), &stop);
                if (*stop == 0 && std::isfinite(value)) thing.numbers.push_back(value);
                else {
                    std::string rest;
                    std::getline(words, rest);
                    thing.word = word + rest;
                    break;
                }
            }
            if (kind == 'T') {
                // The number of lines stands last since 2003; the older files have texts of one line.
                const int count = thing.numbers.size() >= 9 ? std::max(1, static_cast<int>(thing.number(8))) : 1;
                for (int i = 0; i < count && m_at < m_lines.size(); ++i) thing.word += (i ? "\n" : "") + m_lines[m_at++];
                thing.word = withOverbars(thing.word);
            } else if (kind == 'H') {
                const int count = thing.numbers.empty() ? 0 : static_cast<int>(std::clamp(thing.numbers.back(), 0.0, 1e6));
                for (int i = 0; i < count && m_at < m_lines.size(); ++i) thing.path.push_back(m_lines[m_at++]);
            } else if (kind == 'G') {
                if (m_at < m_lines.size()) thing.word = m_lines[m_at++];
                if (thing.number(6) == 1) while (m_at < m_lines.size() && m_lines[m_at] != ".") thing.data += m_lines[m_at++];
                if (thing.number(6) == 1) ++m_at;
            } else if (std::string("vCNUPLBVAF").find(kind) == std::string::npos) {
                continue;   // of a later version
            }
            made.push_back(std::move(thing));
        }
        if (end) throw std::runtime_error("The schematic of gEDA cannot be read: the file is damaged");
        return made;
    }

private:
    std::vector<std::string> m_lines;
    std::size_t m_at = 0;
};

Coord mils(double value) { return checkedCoord(value * kMil); }
Point at(const Thing& thing, std::size_t i) { return {mils(thing.number(i)), mils(thing.number(i + 1))}; }

struct Attribute {
    std::string name, value;
    const Thing* text = nullptr;
    bool visible() const { return text && text->number(4) != 0; }
};
std::vector<Attribute> attributesOf(const std::vector<Thing>& things) {
    std::vector<Attribute> made;
    for (const Thing& thing : things) {
        if (thing.kind != 'T') continue;
        const std::size_t sign = thing.word.find('=');
        if (sign == std::string::npos || sign == 0 || thing.word[sign - 1] == ' ') continue;
        made.push_back({thing.word.substr(0, sign), thing.word.substr(sign + 1), &thing});
    }
    return made;
}
const Attribute* find(const std::vector<Attribute>& all, const std::string& name) {
    for (const Attribute& one : all) if (one.name == name) return &one;
    return nullptr;
}
std::string valueOf(const std::vector<Attribute>& all, const std::string& name) {
    const Attribute* one = find(all, name);
    return one ? one->value : std::string();
}

std::vector<std::string> split(const std::string& text, const std::string& marks) {
    std::vector<std::string> made;
    std::string one;
    for (const char c : text) {
        if (marks.find(c) == std::string::npos) one += c;
        else if (!one.empty()) made.push_back(one), one.clear();
    }
    if (!one.empty()) made.push_back(one);
    return made;
}

SymbolGraphic::Stroke strokeOf(int dash) {
    return dash == 1 ? SymbolGraphic::Stroke::Dotted : dash >= 2 ? SymbolGraphic::Stroke::Dashed : SymbolGraphic::Stroke::Solid;
}

// The lines of a path ("M 1,2 L 3,4 C ... z") as drawings.
std::vector<SymbolGraphic> pathOf(const Thing& thing) {
    std::vector<SymbolGraphic> made;
    std::string all;
    for (const std::string& line : thing.path) all += line + ' ';
    std::vector<Point> run;
    const bool filled = thing.number(6) == 1;
    const auto end = [&](bool closed) {
        if ((closed || filled) && run.size() >= 3) {
            if (run.front() == run.back()) run.pop_back();
            made.push_back(shapeOf(run, filled));
        } else {
            for (std::size_t i = 1; i < run.size(); ++i) if (run[i - 1] != run[i]) made.push_back(lineOf(run[i - 1], run[i]));
        }
        run.clear();
    };
    double x = 0, y = 0, startX = 0, startY = 0;
    std::size_t i = 0;
    const auto number = [&](double& value) {
        while (i < all.size() && (std::isspace(static_cast<unsigned char>(all[i])) || all[i] == ',')) ++i;
        char* stop = nullptr;
        value = std::strtod(all.c_str() + i, &stop);
        const bool good = stop != all.c_str() + i && std::isfinite(value);
        i = static_cast<std::size_t>(stop - all.c_str());
        return good;
    };
    char command = 0;
    while (i < all.size()) {
        if (std::isspace(static_cast<unsigned char>(all[i])) || all[i] == ',') { ++i; continue; }
        if (std::isalpha(static_cast<unsigned char>(all[i]))) command = all[i++];
        const bool relative = std::islower(static_cast<unsigned char>(command));
        const char what = static_cast<char>(std::toupper(static_cast<unsigned char>(command)));
        if (what == 'Z') {
            end(true);
            x = startX, y = startY, command = 0;
        } else if (what == 'M' || what == 'L') {
            double a = 0, b = 0;
            if (!number(a) || !number(b)) break;
            x = relative ? x + a : a, y = relative ? y + b : b;
            if (what == 'M') {
                end(false);
                startX = x, startY = y, command = relative ? 'l' : 'L';
            } else if (run.empty()) run.push_back({mils(startX), mils(startY)});
            run.push_back({mils(x), mils(y)});
        } else if (what == 'C') {
            double p[6];
            bool good = true;
            for (double& value : p) good = good && number(value);
            if (!good) break;
            if (relative) for (int k = 0; k < 6; ++k) p[k] += k % 2 ? y : x;
            if (run.empty()) run.push_back({mils(x), mils(y)});
            for (int k = 1; k <= 16; ++k) {
                const double t = k / 16.0, s = 1 - t;
                run.push_back({mils(s * s * s * x + 3 * s * s * t * p[0] + 3 * s * t * t * p[2] + t * t * t * p[4]),
                               mils(s * s * s * y + 3 * s * s * t * p[1] + 3 * s * t * t * p[3] + t * t * t * p[5])});
            }
            x = p[4], y = p[5];
        } else break;
    }
    end(false);
    for (SymbolGraphic& one : made) one.stroke = strokeOf(static_cast<int>(thing.number(3)));
    return made;
}

// What a thing draws; nothing for one that is no drawing.
std::vector<SymbolGraphic> drawingOf(const Thing& thing) {
    std::vector<SymbolGraphic> made;
    if (thing.kind == 'L') made = {lineOf(at(thing, 0), at(thing, 2))}, made[0].stroke = strokeOf(static_cast<int>(thing.number(7)));
    else if (thing.kind == 'B') {
        const Point a = at(thing, 0);
        made = {boxOf(a, {a.x + mils(thing.number(2)), a.y + mils(thing.number(3))}, thing.number(10) == 1)};
        made[0].stroke = strokeOf(static_cast<int>(thing.number(7)));
    } else if (thing.kind == 'V') {
        made = {circleOf(at(thing, 0), mils(thing.number(2)), thing.number(9) == 1)};
        made[0].stroke = strokeOf(static_cast<int>(thing.number(6)));
    } else if (thing.kind == 'A') {
        made = {arcOf(at(thing, 0), static_cast<double>(mils(thing.number(2))), thing.number(3), thing.number(4))};
        made[0].stroke = strokeOf(static_cast<int>(thing.number(8)));
    } else if (thing.kind == 'H') made = pathOf(thing);
    std::erase_if(made, [](const SymbolGraphic& one) { return one.kind == SymbolGraphic::Kind::Line && one.a == one.b; });
    return made;
}

PinType pinTypeOf(const std::string& type) {
    static const std::map<std::string, PinType> types{{"in", PinType::Input}, {"clk", PinType::Input}, {"out", PinType::Output}, {"io", PinType::Bidirectional},
        {"oc", PinType::OpenCollector}, {"tp", PinType::TriState}, {"tri", PinType::TriState}, {"pas", PinType::Passive}, {"pwr", PinType::PowerIn}};
    const auto found = types.find(type);
    return found == types.end() ? PinType::Unspecified : found->second;
}

struct Symbol {
    SymbolDef def;
    std::vector<int> sequence;   // pinseq of each pin
    std::vector<std::string> nets, slots;
    std::map<std::string, std::string> words;
    bool drawing = false;        // graphical=1: no part of the circuit
};

std::vector<Thing> shortSymbol(const std::string& name) {
    std::vector<Thing> made;
    for (const char* one : kGedaSymbols) {
        const std::string text = one;
        if (text.compare(0, name.size() + 1, name + "|") != 0) continue;
        std::istringstream lines(text);
        std::string line;
        std::getline(lines, line);
        std::vector<std::string> head(1);
        for (const char c : line) if (c == '|') head.emplace_back(); else head.back() += c;
        const auto word = [&](std::vector<Thing>& to, const std::string& text) {
            Thing t;
            t.kind = 'T', t.word = text, t.numbers = {0, 0, 0, 10, 0, 1, 0, 0, 1};
            to.push_back(t);
        };
        if (!head[1].empty()) word(made, "refdes=" + head[1] + "?");
        if (!head[2].empty()) word(made, "device=" + head[2]);
        for (const std::string& net : split(head[3], ";")) word(made, "net=" + net);
        for (const std::string& slot : split(head[4], ";")) word(made, "slotdef=" + slot);
        if (head[5] == "g") word(made, "graphical=1");
        if (name.rfind("nc-", 0) == 0) word(made, "value=NoConnection");
        while (std::getline(lines, line)) {
            Thing thing;
            thing.kind = line[0];
            const std::size_t sign = line.find('=');
            std::istringstream words(line.substr(1, sign == std::string::npos ? sign : sign - 1));
            for (std::string w; words >> w;) if (w != "*") thing.numbers.push_back(std::atof(w.c_str()));
            if (thing.kind == 'P') {
                thing.numbers = {thing.number(0), thing.number(1), thing.number(2), thing.number(3), 1, 0, thing.number(4)};
                std::vector<std::string> said(1);
                for (const char c : line.substr(sign + 1)) if (c == '|') said.emplace_back(); else said.back() += c;
                const char* names[] = {"pinnumber=", "pinseq=", "pinlabel=", "pintype="};
                for (std::size_t i = 0; i < 4 && i < said.size(); ++i) if (!said[i].empty()) word(thing.attached, names[i] + said[i]);
            }
            made.push_back(thing);
        }
        return made;
    }
    return made;
}

Symbol symbolOf(const std::string& name, const std::vector<Thing>& things) {
    Symbol made;
    SymbolDef& def = made.def;
    def.name = name;
    bool names = false, numbers = false;
    for (const Thing& thing : things) {
        if (thing.kind == 'P') {
            const std::vector<Attribute> said = attributesOf(thing.attached);
            const bool second = thing.number(6) == 1;
            const Point tip = at(thing, second ? 2 : 0), body = at(thing, second ? 0 : 2);
            SymbolPin pin;
            pin.at = tip;
            const Coord x = body.x - tip.x, y = body.y - tip.y;
            pin.angle = std::abs(x) >= std::abs(y) ? (x >= 0 ? 0 : 180) : y > 0 ? 90 : 270;
            pin.length = std::max(std::abs(x), std::abs(y));
            pin.number = valueOf(said, "pinnumber"), pin.name = valueOf(said, "pinlabel");
            pin.type = pinTypeOf(valueOf(said, "pintype"));
            const std::string sequence = valueOf(said, "pinseq");
            if (pin.number.empty()) pin.number = sequence.empty() ? std::to_string(def.pins.size() + 1) : sequence;
            if (pin.name == pin.number) pin.name.clear();
            if (const Attribute* label = find(said, "pinlabel")) names = names || label->visible();
            if (const Attribute* number = find(said, "pinnumber")) numbers = numbers || number->visible();
            made.sequence.push_back(sequence.empty() ? static_cast<int>(def.pins.size()) + 1 : std::atoi(sequence.c_str()));
            def.pins.push_back(pin);
        } else if (thing.kind == 'T') {
            const std::size_t sign = thing.word.find('=');
            if (sign != std::string::npos && sign > 0 && thing.word[sign - 1] != ' ') {
                const std::string key = thing.word.substr(0, sign), value = thing.word.substr(sign + 1);
                if (key == "net") made.nets.push_back(value);
                else if (key == "slotdef") made.slots.push_back(value);
                else made.words[key] = value;
            } else if (thing.number(4) != 0 && !thing.word.empty()) {
                // A word drawn in the symbol: ours are centred on their place.
                const SchText note = noteOf(thing.word, at(thing, 0), mils(thing.number(3) * 10), static_cast<int>(thing.number(6)), static_cast<int>(thing.number(7)) / 3 - 1, static_cast<int>(thing.number(7)) % 3 - 1);
                const auto [low, high] = noteRoom(note);
                SymbolGraphic word;
                word.kind = SymbolGraphic::Kind::Text, word.text = thing.word, word.radius = mils(thing.number(3) * 10);
                word.a = {(low.x + high.x) / 2, (low.y + high.y) / 2};
                def.graphics.push_back(word);
            }
        } else {
            for (const SymbolGraphic& one : drawingOf(thing)) def.graphics.push_back(one);
        }
    }
    def.hidePinNames = !names, def.hidePinNumbers = !numbers;
    made.drawing = made.words["graphical"] == "1";
    def.footprint = made.words["footprint"];
    return made;
}

class Project {
public:
    explicit Project(KicadProjectReport* report) : m_report(report) {}

    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }

    void tellMissing() {
        if (m_missing.empty()) return;
        std::string names;
        for (const std::string& name : m_missing) names += (names.empty() ? "" : ", ") + name;
        note("These symbols were not found and their parts came over without pins: " + names + ". Put the library of the project beside the schematic, or install gEDA, and import it again.");
    }

    // The folders with symbols: of the system, of the user, of the project; a later one goes before an earlier one.
    void libraries(const std::filesystem::path& folder) {
        namespace fs = std::filesystem;
        if (const char* data = std::getenv("GEDADATA")) scan(fs::path(data) / "sym");
        for (const char* place : {"/usr/share/gEDA/sym", "/usr/local/share/gEDA/sym", "/usr/share/lepton-eda/sym", "/usr/local/share/lepton-eda/sym"}) scan(place);
        if (const char* home = std::getenv("HOME")) {
            for (const char* file : {".gEDA/gafrc", ".gEDA/gschemrc", ".config/lepton-eda/gafrc"}) settings(fs::path(home) / file);
        }
        if (folder.empty()) return;
        for (const char* file : {"gafrc", "gschemrc", "lepton.conf", "geda.conf"}) settings(folder / file);
        scan(folder, true);   // folders nobody named are only looked at for what is nowhere else
        scan(folder / "sym");
        scan(folder.parent_path() / "sym");
    }

    Schematic page(const std::string& text, const std::filesystem::path& folder, const std::string& above, const std::set<std::string>& ports, std::vector<std::string> opened);

private:
    KicadProjectReport* m_report;
    std::set<std::string> m_said;
    std::map<std::string, std::filesystem::path> m_files;   // "resistor-1.sym" -> where it is
    std::map<std::string, std::optional<Symbol>> m_symbols;
    std::set<std::string> m_missing;
    int m_supplies = 0, m_sheets = 0;

    void scan(const std::filesystem::path& folder, bool guessed = false) {
        std::error_code error;
        std::filesystem::recursive_directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, error), end;
        for (int seen = 0; !error && it != end && seen < 200'000; it.increment(error), ++seen) {
            if (it.depth() > 8) it.disable_recursion_pending();
            if (it->path().extension() != ".sym") continue;
            const std::string name = it->path().filename().string();
            if (!guessed || it.depth() == 0) m_files[name] = it->path();
            else if (shortSymbol(it->path().stem().string()).empty()) m_files.emplace(name, it->path());
        }
    }
    void settings(const std::filesystem::path& file) {
        std::ifstream in(file);
        bool libraries = file.extension() != ".conf";
        for (std::string line; std::getline(in, line);) {
            const std::size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos) continue;
            line = line.substr(first, line.find_last_not_of(" \t\r") + 1 - first);
            std::string named;
            if (file.extension() == ".conf") {
                if (line[0] == '[') libraries = lowerCase(line) == "[libs]";
                const std::size_t sign = line.find('=');
                if (!libraries || line.rfind("component-library", 0) != 0 || sign == std::string::npos) continue;
                named = line.substr(line.find_first_not_of(" \t", sign + 1) == std::string::npos ? line.size() : line.find_first_not_of(" \t", sign + 1));
            } else {
                if (line.rfind("(component-library", 0) != 0) continue;
                const std::size_t open = line.find('"'), close = line.find('"', open + 1);
                if (open == std::string::npos || close == std::string::npos) continue;
                named = line.substr(open + 1, close - open - 1);
            }
            if (!named.empty()) scan(file.parent_path() / named);
        }
    }
    const Symbol* symbol(const std::string& name) {
        if (const auto known = m_symbols.find(name); known != m_symbols.end()) return known->second ? &*known->second : nullptr;
        std::optional<Symbol>& made = m_symbols[name];
        const std::string plain = name.size() > 4 && name.compare(name.size() - 4, 4, ".sym") == 0 ? name.substr(0, name.size() - 4) : name;
        if (const auto file = m_files.find(name); file != m_files.end()) {
            try {
                made = symbolOf(plain, Reader(asUtf8(readTextFile(file->second.string()))).all());
            } catch (const std::exception&) {
                note("A file with a symbol could not be read: " + name);
            }
        }
        if (!made) if (const std::vector<Thing> known = shortSymbol(plain); !known.empty()) made = symbolOf(plain, known);
        return made ? &*made : nullptr;
    }
};

Schematic Project::page(const std::string& text, const std::filesystem::path& folder, const std::string& above, const std::set<std::string>& ports, std::vector<std::string> opened) {
    if (++m_sheets > 500 || opened.size() > 20) throw std::runtime_error("The schematic of gEDA has too many sheets in sheets");
    const std::vector<Thing> things = Reader(asUtf8(text)).all();
    Schematic made;
    std::vector<std::pair<Point, Point>> runs;
    for (const Thing& thing : things) if (thing.kind == 'N' || thing.kind == 'P') runs.push_back({at(thing, 0), at(thing, 2)});
    const auto wired = [&](Point p) {
        return std::any_of(runs.begin(), runs.end(), [&](const auto& run) {
            const auto& [a, b] = run;
            return (p.x - a.x) * static_cast<double>(b.y - a.y) == (p.y - a.y) * static_cast<double>(b.x - a.x) && p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) && p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
        });
    };
    std::set<std::string> supplied;   // parts whose supply pins are drawn already
    for (const Thing& thing : things) {
        const std::vector<Attribute> said = attributesOf(thing.attached);
        if (thing.kind == 'N' || thing.kind == 'U') {
            const Point a = at(thing, 0), b = at(thing, 2);
            if (a != b) made.wires.push_back({a, b, thing.kind == 'U'});
            if (const std::string name = valueOf(said, "netname"); !name.empty() && thing.kind == 'N') made.labels.push_back({name, a});
        } else if (thing.kind == 'P') {
            // A pin drawn on the sheet itself: a wire.
            if (at(thing, 0) != at(thing, 2)) made.wires.push_back({at(thing, 0), at(thing, 2)});
            if (const std::string name = valueOf(said, "pinlabel"); !name.empty()) made.labels.push_back({name, at(thing, thing.number(6) == 1 ? 2 : 0)});
        } else if (thing.kind == 'T') {
            if (thing.number(4) == 0 || thing.word.empty()) continue;
            std::string words = thing.word;
            const std::size_t sign = words.find('=');
            const bool attribute = sign != std::string::npos && sign > 0 && words[sign - 1] != ' ';
            if (attribute && thing.number(5) == 1) words = words.substr(sign + 1);
            if (attribute && thing.number(5) == 2) words = words.substr(0, sign);
            const int corner = thing.numbers.size() >= 8 ? static_cast<int>(thing.number(7)) : 0;
            made.texts.push_back(noteOf(words, at(thing, 0), mils(thing.number(3) * 10), static_cast<int>(thing.number(6)), corner / 3 - 1, corner % 3 - 1));
        } else if (thing.kind == 'G') {
            std::string data = fromBase64(thing.data);
            if (thing.number(6) != 1 && !thing.word.empty() && std::filesystem::path(thing.word).is_relative()) {
                std::ifstream in(folder / thing.word, std::ios::binary);
                data.assign(std::istreambuf_iterator<char>(in), {});
            }
            SchImage image = makeImage(data, at(thing, 0));
            if (image.data.empty()) { note("A picture on the sheet was left out: it is not in the file, or no PNG or JPEG."); continue; }
            image.width = mils(thing.number(2)), image.height = mils(thing.number(3)), image.rotation = ((static_cast<int>(thing.number(4)) / 90 * 90) % 360 + 360) % 360;
            if (image.width > 0 && image.height > 0) made.images.push_back(image);
        } else if (thing.kind == 'C') {
            std::string name = thing.word;
            if (name.rfind("EMBEDDED", 0) == 0) name = name.substr(8);
            if (name.rfind("title-", 0) == 0 || name.rfind("title_", 0) == 0) {
                note("The frames of the sheets were left out: the frame of ctrlEDA is used.");
                continue;
            }
            const std::string plain = name.size() > 4 && name.compare(name.size() - 4, 4, ".sym") == 0 ? name.substr(0, name.size() - 4) : name;
            const std::string named = valueOf(said, "refdes");
            // A symbol kept in the file stands where it is placed: taken back to its own origin.
            std::optional<Symbol> kept;
            if (!thing.inside.empty()) {
                std::vector<Thing> own = thing.inside;
                bool absolute = false;
                for (const Thing& one : own) if (one.kind == 'P') absolute = absolute || std::hypot(one.number(0), one.number(1)) > 0.5 * std::hypot(thing.number(0), thing.number(1));
                kept = symbolOf(plain, own);
                if (absolute) {
                    const Point origin = at(thing, 0);
                    const int turn = static_cast<int>(thing.number(3));
                    SchSymbol placed;
                    const auto back = [&](Point& p) {
                        double x = static_cast<double>(p.x - origin.x), y = static_cast<double>(p.y - origin.y);
                        if (thing.number(4) == 1) x = -x;
                        for (int k = 0; k < turn / 90; ++k) std::tie(x, y) = std::pair{y, -x};
                        p = {static_cast<Coord>(std::llround(x)), static_cast<Coord>(std::llround(y))};
                    };
                    for (SymbolPin& pin : kept->def.pins) {
                        Point body = pin.at;
                        (pin.angle == 0 ? body.x : pin.angle == 180 ? body.x : body.y) += pin.angle == 0 || pin.angle == 90 ? pin.length : -pin.length;
                        back(pin.at), back(body);
                        const Coord x = body.x - pin.at.x, y = body.y - pin.at.y;
                        pin.angle = std::abs(x) >= std::abs(y) ? (x >= 0 ? 0 : 180) : y > 0 ? 90 : 270;
                    }
                    for (SymbolGraphic& one : kept->def.graphics) {
                        if (one.kind == SymbolGraphic::Kind::Arc && thing.number(4) == 1) one.radius = -one.radius;
                        back(one.a), back(one.b);
                        for (Point& p : one.points) back(p);
                    }
                }
            }
            const Symbol* known = kept ? &*kept : symbol(name);
            const int turn = ((static_cast<int>(thing.number(3)) % 360) + 360) % 360 / 90 * 90;
            const bool mirror = thing.number(4) == 1;

            SchSymbol placed;
            if (known) placed.symbol = known->def;
            placed.position = at(thing, 0), placed.mirror = mirror;
            placed.rotation = mirror ? (360 - turn) % 360 : turn;   // gEDA turns first and mirrors then
            // Some symbols name the wrong end of a pin as the one that connects: the end a wire is on is believed.
            for (SymbolPin& pin : placed.symbol.pins) {
                SymbolPin other = pin;
                (pin.angle % 180 == 0 ? other.at.x : other.at.y) += pin.angle < 180 ? pin.length : -pin.length;
                other.angle = (pin.angle + 180) % 360;
                if (!wired(pinPosition(placed, pin)) && wired(pinPosition(placed, other))) pin = other;
            }

            std::string source = valueOf(said, "source").empty() && known && known->words.count("source") ? known->words.at("source") : valueOf(said, "source");
            if (source.size() < 5 || lowerCase(source).compare(source.size() - 4, 4, ".sch") != 0) source.clear();
            if (!source.empty()) {
                // The sheet behind the symbol, by its pins joined to the symbols of the same reference inside.
                SchSheetBox box;
                box.name = named.empty() ? plain : named;
                for (int n = 2; std::any_of(made.boxes.begin(), made.boxes.end(), [&](const SchSheetBox& other) { return other.name == box.name; }); ++n) box.name = (named.empty() ? plain : named) + " " + std::to_string(n);
                std::set<std::string> names;
                Point low = placed.position, high{low.x + 20 * mils(100), low.y + 15 * mils(100)};
                for (std::size_t i = 0; i < placed.symbol.pins.size(); ++i) {
                    const Point p = pinPosition(placed, placed.symbol.pins[i]);
                    if (i == 0) low = high = p;
                    low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
                }
                if (high.x - low.x < 4 * kSchematicGrid) high.x = low.x + 4 * kSchematicGrid;
                const bool across = std::any_of(placed.symbol.pins.begin(), placed.symbol.pins.end(), [](const SymbolPin& pin) { return pin.angle == 90 || pin.angle == 270; });
                if (!across) low.y -= kSchematicGrid, high.y += kSchematicGrid;
                if (high.y - low.y < 2 * kSchematicGrid) high.y = low.y + 2 * kSchematicGrid;
                box.position = low, box.width = high.x - low.x, box.height = high.y - low.y;
                for (const SymbolPin& pin : placed.symbol.pins) {
                    const std::string label = pin.name.empty() ? pin.number : pin.name;
                    const Point p = pinPosition(placed, pin);
                    if (!names.insert(label).second) { note("A sheet has two pins of one name; the first was taken."); continue; }
                    // A pin that ends inside the box gets a wire to its edge.
                    Point edge = p;
                    if (p.x != low.x && p.x != high.x && p.y != low.y && p.y != high.y) edge.x = p.x - low.x < high.x - p.x ? low.x : high.x, made.wires.push_back({p, edge});
                    box.pins.push_back({label, edge, pin.type == PinType::Input ? LabelShape::Input : pin.type == PinType::Output ? LabelShape::Output : LabelShape::Bidirectional});
                }
                const int index = made.addSheet(box);
                std::vector<std::pair<std::string, Schematic>> pages;
                for (const std::string& file : split(source, ", ")) {
                    const std::filesystem::path path = folder / file;
                    if (std::find(opened.begin(), opened.end(), path.lexically_normal().string()) != opened.end()) { note("A sheet that holds itself was left out: " + file); continue; }
                    std::error_code error;
                    if (!std::filesystem::exists(path, error)) { note("The file of a sheet is not there; the sheet came over empty: " + file); continue; }
                    std::vector<std::string> further = opened;
                    further.push_back(path.lexically_normal().string());
                    pages.push_back({std::filesystem::path(file).stem().string(), page(readTextFile(path.string()), path.parent_path(), above + box.name + "/", names, further)});
                }
                if (!pages.empty()) made.children[static_cast<std::size_t>(index)] = pagesTogether(std::move(pages));
                continue;
            }

            if (!known) m_missing.insert(plain);
            if (known && (plain.rfind("nc-", 0) == 0 || known->words.count("value") > 0) && lowerCase(known->words.count("value") ? known->words.at("value") : valueOf(said, "value")) == "noconnection") {
                for (const SymbolPin& pin : placed.symbol.pins) made.noConnects.push_back(pinPosition(placed, pin));
                continue;
            }
            const std::string device = valueOf(said, "device").empty() && known && known->words.count("device") ? known->words.at("device") : valueOf(said, "device");
            // The way in and out of a sheet: its reference is the name of a pin of the box outside.
            if (known && placed.symbol.pins.size() == 1 && !named.empty() && (ports.count(named) || (ports.empty() && (device == "INPUT" || device == "OUTPUT" || device == "IO")))) {
                SchLabel way{named, pinPosition(placed, placed.symbol.pins[0])};
                way.hierarchical = ports.count(named) > 0, way.global = !way.hierarchical;
                way.shape = device == "INPUT" ? LabelShape::Input : device == "OUTPUT" ? LabelShape::Output : LabelShape::Bidirectional;
                made.labels.push_back(way);
                continue;
            }

            std::vector<std::string> nets;
            for (const Attribute& one : said) if (one.name == "net") nets.push_back(one.value);
            if (nets.empty() && known) nets = known->nets;
            if (known && known->nets.empty() && placed.symbol.pins.size() == 1 && !nets.empty() && (device == "INPUT" || device == "OUTPUT" || device == "IO")) {
                made.labels.push_back({nets[0].substr(0, nets[0].find(':')), pinPosition(placed, placed.symbol.pins[0]), true, false, device == "INPUT" ? LabelShape::Input : device == "OUTPUT" ? LabelShape::Output : LabelShape::Bidirectional});
                continue;
            }
            if (known && placed.symbol.pins.size() == 1 && named.empty() && !nets.empty()) {
                // A supply symbol: "net=GND:1".
                placed.value = nets[0].substr(0, nets[0].find(':'));
                placed.symbol.power = true, placed.symbol.prefix = "#PWR", placed.symbol.pins[0].type = PinType::PowerIn;
                placed.reference = "#PWR" + std::to_string(++m_supplies);
                placed.hideReference = true;
                if (!placed.value.empty()) made.symbols.push_back(placed);
                continue;
            }
            const bool drawing = known && (known->drawing || valueOf(said, "graphical") == "1");
            if (known && (placed.symbol.pins.empty() || (drawing && named.empty()))) {
                // Only drawn: its lines go on the sheet.
                for (SymbolGraphic one : placed.symbol.graphics) {
                    if (one.kind == SymbolGraphic::Kind::Text) {
                        made.texts.push_back(noteOf(one.text, symbolPoint(placed, one.a), one.radius, 0, 0, 0));
                        continue;
                    }
                    one.a = symbolPoint(placed, one.a), one.b = symbolPoint(placed, one.b);
                    if (one.kind == SymbolGraphic::Kind::Arc && mirror) one.radius = -one.radius;
                    for (Point& p : one.points) p = symbolPoint(placed, p);
                    made.drawings.push_back(one);
                }
                if (named.empty()) continue;
            }

            placed.symbol.name = plain;
            placed.reference = (above.empty() || named.empty() ? "" : above) + (named.empty() ? "?" : named);
            placed.symbol.prefix = prefixOfReference(named.empty() && known && known->words.count("refdes") ? known->words.at("refdes") : named);
            if (named.empty()) placed.reference = placed.symbol.prefix + "?";
            const std::string value = valueOf(said, "value");
            placed.value = !value.empty() ? value : !device.empty() ? device : plain;
            placed.footprint = valueOf(said, "footprint").empty() ? placed.symbol.footprint : valueOf(said, "footprint");
            placed.symbol.footprint = placed.footprint;
            static const std::set<std::string> known_words{"refdes", "value", "footprint", "net", "symversion", "slot", "slotdef", "numslots", "graphical", "pins", "class"};
            for (const Attribute& one : said) {
                if (known_words.count(one.name) || one.value.empty()) continue;
                const std::string key = lowerCase(one.name);
                placed.fields[key == "documentation" ? "datasheet" : key == "manufacturer_part_number" || key == "partno" || key == "mfr_pn" ? "mpn" : key] = one.value;
            }
            if (drawing) placed.doNotPlace = true;

            // One slot of several in a part: its pins have the numbers the slot gives them, in their sequence.
            std::vector<std::string> slots;
            for (const Attribute& one : said) if (one.name == "slotdef") slots.push_back(one.value);
            if (slots.empty() && known) slots = known->slots;
            if (known && slots.size() > 1) {
                const std::string given = valueOf(said, "slot").empty() && known->words.count("slot") ? known->words.at("slot") : valueOf(said, "slot");
                const int slot = given.empty() ? 1 : std::atoi(given.c_str());
                placed.symbol.units = static_cast<int>(slots.size()), placed.unit = std::clamp(slot, 1, placed.symbol.units);
                for (const std::string& one : slots) {
                    const std::size_t sign = one.find(':');
                    if (sign == std::string::npos || std::atoi(one.c_str()) != slot) continue;
                    const std::vector<std::string> numbers = split(one.substr(sign + 1), ", ");
                    for (std::size_t i = 0; i < placed.symbol.pins.size(); ++i) {
                        const int sequence = known->sequence[i];
                        if (sequence >= 1 && static_cast<std::size_t>(sequence) <= numbers.size()) placed.symbol.pins[i].number = numbers[static_cast<std::size_t>(sequence) - 1];
                    }
                }
            }

            // "net=GND:7": a pin on a net without a wire. One the symbol does not draw is added under it, once for all slots.
            if (known) {
                Point low, high;
                bool any = false;
                const auto take = [&](Point p) { low = any ? Point{std::min(low.x, p.x), std::min(low.y, p.y)} : p, high = any ? Point{std::max(high.x, p.x), std::max(high.y, p.y)} : p, any = true; };
                for (const SymbolPin& pin : placed.symbol.pins) take(pin.at);
                for (const SymbolGraphic& one : placed.symbol.graphics) for (Point p : graphicCorners(one)) take(p);
                Point next{(low.x / kSchematicGrid) * kSchematicGrid, (low.y / kSchematicGrid - 3) * kSchematicGrid};
                const bool first = supplied.insert(placed.reference).second || named.empty();
                std::vector<std::pair<std::string, std::string>> joined;
                for (const std::string& one : nets) {
                    const std::size_t sign = one.find(':');
                    if (sign == std::string::npos) continue;
                    for (const std::string& number : split(one.substr(sign + 1), ", ")) {
                        const bool drawn = std::any_of(placed.symbol.pins.begin(), placed.symbol.pins.end(), [&](const SymbolPin& pin) { return pin.number == number; });
                        if (!drawn) {
                            if (!first) continue;
                            SymbolPin pin;
                            pin.number = number, pin.name = one.substr(0, sign), pin.at = next, pin.angle = 90, pin.length = kSchematicGrid, pin.type = PinType::PowerIn;
                            next.x += 2 * kSchematicGrid;
                            placed.symbol.pins.push_back(pin);
                        }
                        joined.push_back({number, one.substr(0, sign)});
                    }
                }
                for (const auto& [number, net] : joined) {
                    for (const SymbolPin& pin : placed.symbol.pins) if (pin.number == number) { made.labels.push_back({net, pinPosition(placed, pin), true}); break; }
                }
            }
            const SymbolTexts usual = symbolTexts(placed);
            const auto place = [&](const char* attribute, const std::string& words, Point otherwise, Point& shift, bool& hidden, bool& upright) {
                const Attribute* one = find(said, attribute);
                if (!one) return;
                hidden = !one->visible();
                const int corner = static_cast<int>(one->text->number(7));
                upright = static_cast<int>(one->text->number(6)) % 180 == 90;
                if (!hidden && !upright) shift = shiftOfText(at(*one->text, 0), corner / 3 - 1, words, otherwise, usual.centred);
                upright = false;
            };
            if (usual.hasReference) place("refdes", placed.reference, usual.reference, placed.referenceShift, placed.hideReference, placed.referenceUpright);
            place(value.empty() ? "device" : "value", placed.value, usual.value, placed.valueShift, placed.hideValue, placed.valueUpright);
            made.symbols.push_back(placed);
        } else {
            for (const SymbolGraphic& one : drawingOf(thing)) made.drawings.push_back(one);
        }
    }
    return made;
}

}  // namespace

bool isGedaSchematic(const std::string& text) {
    // "v 20130925 2": the version of the program and of the format.
    std::istringstream in(text.substr(0, 400));
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#' || line == "\r") continue;
        std::istringstream words(line);
        std::string letter, number;
        words >> letter >> number;
        return letter == "v" && number.size() == 8 && number.find_first_not_of("0123456789") == std::string::npos;
    }
    return false;
}

Schematic importGedaSchematic(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const std::string text = readTextFile(path);
    if (!isGedaSchematic(text)) throw std::runtime_error("This is no schematic of gEDA");
    Project project(report);
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    project.libraries(folder);
    // The pages of the design, when a project file of gsch2pcb lists them.
    std::vector<fs::path> files{file};
    std::error_code error;
    for (const fs::directory_entry& one : fs::directory_iterator(folder, error)) {
        const std::string name = one.path().filename().string();
        if (name != "project" && one.path().extension() != ".gsch2pcb" && one.path().extension() != ".prj") continue;
        std::ifstream in(one.path());
        std::vector<fs::path> listed;
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("schematics", 0) == 0) for (const std::string& word : split(line.substr(10), " \t\r")) if (fs::exists(folder / word, error)) listed.push_back(folder / word);
        }
        if (std::any_of(listed.begin(), listed.end(), [&](const fs::path& p) { return p.filename() == file.filename(); })) files = listed;
    }
    std::vector<std::pair<std::string, Schematic>> pages;
    for (const fs::path& one : files) pages.push_back({one.stem().string(), project.page(one == file ? text : readTextFile(one.string()), folder, "", {}, {one.lexically_normal().string()})});
    project.tellMissing();
    Schematic made = pagesTogether(std::move(pages));
    finishSchematic(made, report);
    return made;
}

}  // namespace ctrleda::io
