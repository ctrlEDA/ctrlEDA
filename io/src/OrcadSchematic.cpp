// Schematics of OrCAD Capture. What is in the file, OrcadFile.h reads; here it becomes sheets.
#include "ctrleda/io/OrcadSchematic.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <vector>

#include "OrcadFile.h"
#include "TextBoard.h"
#include "TextSheet.h"
#include "ctrleda/core/BasicLibrary.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/AllegroImport.h"
#include "ctrleda/io/AltiumImport.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/View3d.h"

namespace ctrleda::io {

using namespace core;

namespace {

constexpr Coord kUnit = 254'000;   // a hundredth of an inch

Point at(int x, int y) { return {x * kUnit, -y * kUnit}; }
Point at(orcad::Spot p) { return at(p.x, p.y); }

std::string trimmed(const std::string& text) {
    const std::size_t from = text.find_first_not_of(" \t\r\n"), to = text.find_last_not_of(" \t\r\n");
    return from == std::string::npos ? std::string() : text.substr(from, to - from + 1);
}
std::string words(const std::string& text) {
    std::string made;
    const std::string all = asUtf8(text);
    for (std::size_t i = 0; i < all.size(); ++i) {   // a new line is written \r\n, \r\r\n where the program broke it, or \r
        if (all[i] != '\r') made += all[i];
        else if (const std::size_t next = all.find_first_not_of('\r', i); next == std::string::npos || all[next] != '\n') made += '\n', i = std::min(next, all.size()) - 1;
    }
    return trimmed(made);
}

// An active low name has a backslash behind each letter that has the line over it: R\E\S\E\T\ is ~{RESET}.
std::string pinName(const std::string& text) {
    if (text.rfind("$PIN", 0) == 0) return {};
    std::string made;
    bool over = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\') continue;
        const bool now = i + 1 < text.size() && text[i + 1] == '\\';
        if (now != over) made += now ? "~{" : "}", over = now;
        made += text[i];
    }
    if (over) made += '}';
    return asUtf8(made);
}

PinType typeOf(int type) {
    switch (type) {
        case 0: return PinType::Input;
        case 1: return PinType::Bidirectional;
        case 2: return PinType::Output;
        case 3: case 6: return PinType::OpenCollector;
        case 5: return PinType::TriState;
        case 7: return PinType::PowerIn;
        default: return PinType::Passive;
    }
}
LabelShape shapeOfPin(int type) { return type == 0 ? LabelShape::Input : type == 2 ? LabelShape::Output : type == 5 ? LabelShape::TriState : type == 1 ? LabelShape::Bidirectional : LabelShape::Passive; }

// D[7:0], D[7-0], D[7..0] and D7:0 are written D[7..0].
std::string busName(const std::string& name) {
    const std::size_t open = name.find('['), close = name.find(']');
    if (open == std::string::npos || close == std::string::npos || close < open) return name;
    std::string range = name.substr(open + 1, close - open - 1);
    const std::size_t from = range.find_first_not_of("0123456789");
    if (from == std::string::npos || from == 0) return name;
    const std::size_t to = range.find_first_of("0123456789", from);
    if (to == std::string::npos) return name;
    const std::string between = trimmed(range.substr(from, to - from));
    if (between != ":" && between != "-" && between != "..") return name;
    return trimmed(name.substr(0, open)) + "[" + range.substr(0, from) + ".." + range.substr(to) + "]";
}

// The signals of a bus, D[7..0]: D7 to D0. None of a plain name.
std::vector<std::string> signalsOf(const std::string& name) {
    const std::size_t open = name.find('['), dots = name.find("..", open == std::string::npos ? 0 : open), close = name.find(']');
    if (open == std::string::npos || dots == std::string::npos || close == std::string::npos || dots > close) return {};
    const long from = std::atol(name.c_str() + open + 1), to = std::atol(name.c_str() + dots + 2);
    std::vector<std::string> all;
    if (std::abs(from - to) < 1024) for (long i = from;; i += from <= to ? 1 : -1) { all.push_back(name.substr(0, open) + std::to_string(i)); if (i == to) break; }
    return all;
}

// The lines, shapes and texts of a drawing. `place` says where a point of it lies.
struct Drawing {
    std::vector<SymbolGraphic> lines;
    std::vector<const orcad::Drawn*> texts, pictures;
};
Drawing drawingOf(const std::vector<orcad::Drawn>& all, bool sheet) {
    using Kind = orcad::Drawn::Kind;
    Drawing made;
    for (const orcad::Drawn& one : all) {
        std::vector<SymbolGraphic> now;
        const bool filled = one.fill == 0;
        const Point a = at(one.x1, one.y1), b = at(one.x2, one.y2);
        const Point centre{(a.x + b.x) / 2, (a.y + b.y) / 2};
        const double rx = std::abs(static_cast<double>(b.x - a.x)) / 2, ry = std::abs(static_cast<double>(b.y - a.y)) / 2;
        const auto on = [&](double t) { return Point{centre.x + static_cast<Coord>(std::llround(rx * std::cos(t))), centre.y + static_cast<Coord>(std::llround(ry * std::sin(t)))}; };
        const auto run = [&](const std::vector<Point>& points) { for (std::size_t i = 1; i < points.size(); ++i) if (points[i - 1] != points[i]) now.push_back(lineOf(points[i - 1], points[i])); };
        switch (one.kind) {
            case Kind::Line: if (a != b) now.push_back(lineOf(a, b)); break;
            case Kind::Rect: if (a.x != b.x || a.y != b.y) now.push_back(boxOf(a, b, filled)); break;
            case Kind::Ellipse:
                if (rx <= 0 || ry <= 0) break;
                if (std::abs(rx - ry) < 1000) now.push_back(circleOf(centre, static_cast<Coord>(std::llround(rx)), filled));
                else {
                    std::vector<Point> ring;
                    for (int i = 0; i < 40; ++i) ring.push_back(on(2 * 3.14159265358979323846 * i / 40));
                    now.push_back(shapeOf(ring, filled));
                }
                break;
            case Kind::Arc: {   // against the clock as it is seen, from the start to the end
                if (rx <= 0 || ry <= 0) break;
                const auto angle = [&](orcad::Spot p) { const Point q = at(p); return std::atan2(static_cast<double>(q.y - centre.y) / ry, static_cast<double>(q.x - centre.x) / rx); };
                const double from = angle(one.start);
                double sweep = angle(one.end) - from;
                while (sweep <= 1e-6) sweep += 2 * 3.14159265358979323846;
                if (std::abs(rx - ry) < 1000) now.push_back(arcOf(centre, rx, from * 180 / 3.14159265358979323846, sweep * 180 / 3.14159265358979323846));
                else {
                    std::vector<Point> points;
                    for (int i = 0; i <= 20; ++i) points.push_back(on(from + sweep * i / 20));
                    run(points);
                }
                break;
            }
            case Kind::Polygon: {
                std::vector<Point> points;
                for (orcad::Spot p : one.points) if (points.empty() || points.back() != at(p)) points.push_back(at(p));
                while (points.size() > 1 && points.front() == points.back()) points.pop_back();
                if (points.size() >= 3) now.push_back(shapeOf(points, filled));
                break;
            }
            case Kind::Polyline: {
                std::vector<Point> points;
                for (orcad::Spot p : one.points) points.push_back(at(p));
                run(points);
                break;
            }
            case Kind::Bezier: {
                std::vector<Point> points;
                for (std::size_t k = 0; k + 3 < one.points.size(); k += 3) for (int i = k == 0 ? 0 : 1; i <= 8; ++i) {
                    const double t = i / 8.0, u = 1 - t, w[4] = {u * u * u, 3 * u * u * t, 3 * u * t * t, t * t * t};
                    double x = 0, y = 0;
                    for (std::size_t n = 0; n < 4; ++n) { const Point p = at(one.points[k + n]); x += w[n] * static_cast<double>(p.x), y += w[n] * static_cast<double>(p.y); }
                    points.push_back({static_cast<Coord>(std::llround(x)), static_cast<Coord>(std::llround(y))});
                }
                run(points);
                break;
            }
            case Kind::Text: if (!words(one.text).empty()) made.texts.push_back(&one); break;
            case Kind::Picture: made.pictures.push_back(&one); break;
        }
        for (SymbolGraphic& graphic : now) {
            graphic.stroke = one.line == 1 || one.line == 3 || one.line == 4 ? SymbolGraphic::Stroke::Dashed : one.line == 2 ? SymbolGraphic::Stroke::Dotted : SymbolGraphic::Stroke::Solid;
            if (one.width == 1 || one.width == 2) graphic.width = one.width == 1 ? 762'000 : 1'270'000;
            else if (sheet) graphic.width = 0;
            made.lines.push_back(std::move(graphic));
        }
    }
    return made;
}

// A bitmap as Windows keeps it, without the head of a file, as PNG. Empty when it is of a kind not known here.
std::string pngOf(const std::string& dib) {
    const auto number = [&](std::size_t from, int size) {
        std::uint32_t value = 0;
        for (int i = 0; i < size && from + static_cast<std::size_t>(i) < dib.size(); ++i) value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(dib[from + static_cast<std::size_t>(i)])) << (8 * i);
        return value;
    };
    std::size_t start = dib.rfind("BM", 0) == 0 ? 14 : 0;
    const std::uint32_t head = number(start, 4);
    if (head < 40 || head > 200 || dib.size() < start + head) return {};
    const auto width = static_cast<std::int32_t>(number(start + 4, 4)), tall = static_cast<std::int32_t>(number(start + 8, 4));
    const int height = std::abs(tall), bits = static_cast<int>(number(start + 14, 2));
    if (width <= 0 || height <= 0 || width > 20'000 || height > 20'000 || number(start + 16, 4) != 0 || (bits != 1 && bits != 4 && bits != 8 && bits != 24 && bits != 32)) return {};
    std::size_t colours = bits <= 8 ? number(start + 32, 4) : 0;
    if (bits <= 8 && (colours == 0 || colours > 256)) colours = std::size_t{1} << bits;
    const std::size_t table = start + head, pixels = table + colours * 4, line = (static_cast<std::size_t>(width) * static_cast<std::size_t>(bits) + 31) / 32 * 4;
    if (pixels > dib.size() || dib.size() - pixels < line * static_cast<std::size_t>(height)) return {};
    Frame frame;
    frame.width = width, frame.height = height;
    frame.rgb.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3);
    std::size_t out = 0;
    for (int y = 0; y < height; ++y) {
        const std::size_t row = pixels + line * static_cast<std::size_t>(tall > 0 ? height - 1 - y : y);
        for (int x = 0; x < width; ++x) {
            std::size_t from = 0;
            if (bits >= 24) from = row + static_cast<std::size_t>(x) * static_cast<std::size_t>(bits / 8);
            else {
                const auto byte = static_cast<std::uint8_t>(dib[row + static_cast<std::size_t>(x) * static_cast<std::size_t>(bits) / 8]);
                const int shift = 8 - bits - (x * bits) % 8;
                const std::size_t index = (byte >> shift) & ((1 << bits) - 1);
                from = table + std::min(index, colours - 1) * 4;
            }
            for (int c = 2; c >= 0; --c) frame.rgb[out++] = static_cast<unsigned char>(dib[from + static_cast<std::size_t>(c)]);
        }
    }
    return encodePng(frame);
}

class Capture {
public:
    Capture(const std::string& bytes, KicadProjectReport* report) : m_report(report), m_streams(readCompoundFile(bytes)) {}

    Schematic read() {
        const auto library = m_streams.find("Library");
        if (library == m_streams.end()) throw std::runtime_error("This is no design of OrCAD Capture");
        m_names = orcad::readNames(library->second);
        if (const auto cache = m_streams.find("Cache"); cache != m_streams.end() && !orcad::readCache(cache->second, m_names, m_symbols, m_packages)) note("Some symbols the file keeps could not be read.");
        std::map<std::string, std::map<std::string, const std::string*>> pages;   // by folder and page, as they are called in the file
        for (const auto& [path, content] : m_streams) {
            const std::vector<std::string> steps = split(path);
            if (steps.size() == 2 && steps[0] == "Packages" && steps[1].rfind("$", 0) != 0) {
                try { orcad::readPackage(content, m_names, m_symbols, m_packages); } catch (const std::runtime_error&) { note("Some symbols the file keeps could not be read."); }
            }
            if (steps.size() == 4 && steps[0] == "Views" && steps[2] == "Pages") pages[steps[1]][steps[3]] = &content;
            if (steps.size() >= 3 && steps[0] == "CIS" && steps[1] == "VariantStore" && path.find("BOM/") != std::string::npos && steps.size() > 4) note("Variants of the bill of materials were not read: the parts are those of the design itself.");
        }
        for (const auto& [folder, all] : pages) {
            std::vector<std::string> order;
            if (const auto said = m_streams.find("Views/" + folder + "/Schematic"); said != m_streams.end()) {
                try { for (const std::string& name : orcad::readPageOrder(said->second, m_names)) if (all.count(stored(name))) order.push_back(stored(name)); } catch (const std::runtime_error&) { order.clear(); }
            }
            for (const auto& [name, content] : all) if (std::find(order.begin(), order.end(), name) == order.end()) order.push_back(name);
            std::vector<orcad::Page>& into = m_folders[lowerCase(plain(folder))];
            for (const std::string& name : order) {
                try {
                    into.push_back(orcad::readPage(*all.at(name), m_names, m_lost));
                } catch (const std::runtime_error&) {
                    note("A page could not be read and was left out: " + words(plain(name)));
                }
            }
        }
        std::string root = lowerCase(m_names.root);
        if (!m_folders.count(root)) {
            root.clear();
            for (const auto& [folder, all] : m_folders) if (root.empty() && !all.empty()) root = folder;
        }
        if (root.empty() || m_folders[root].empty()) throw std::runtime_error("The design of OrCAD Capture has no sheets that can be read");
        for (const auto& [folder, all] : m_folders) for (const orcad::Page& page : all) for (const orcad::Sign& sign : page.supplies) m_everywhere.insert(lowerCase(spelled(nameOf(sign))));
        orcad::Scope uses;
        for (const auto& [folder, all] : pages) {
            if (lowerCase(plain(folder)) != root) continue;
            if (const auto tree = m_streams.find("Views/" + folder + "/Hierarchy/Hierarchy"); tree != m_streams.end()) {
                try { uses = orcad::Uses(tree->second, m_names).read(); } catch (const std::runtime_error&) { note("Which reference a part has in each use of its sheet could not be read: the references are those written on the sheets."); }
            }
        }
        Schematic made = folder(root, uses, {root}, true);
        std::string unused;
        for (const auto& [name, all] : m_folders) if (!m_used.count(name) && !all.empty()) unused += (unused.empty() ? "" : ", ") + words(all.front().name);
        if (!unused.empty()) note("Sheets no other sheet leads to were left out: " + unused);
        if (m_lost > 0) note("Some things on the sheets could not be read and were left out.");
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> listed;   // the nets as the file has them
        for (auto& [name, pins] : m_joined.pins()) {
            if (pins.size() < 2) continue;
            std::string key = name;
            for (int n = 2; listed.count(key); ++n) key = name + " (" + std::to_string(n) + ")";
            listed[key] = std::move(pins);
        }
        compareNets(made, listed, [&](const std::string& words) { note(words); });
        finishSchematic(made, m_report);
        return made;
    }

private:
    KicadProjectReport* m_report;
    std::map<std::string, std::string> m_streams;
    orcad::Names m_names;
    orcad::Symbols m_symbols;
    orcad::Packages m_packages;
    std::map<std::string, std::vector<orcad::Page>> m_folders;   // by their names in small letters
    std::set<std::string> m_used;
    int m_lost = 0, m_supplies = 0;

    void note(const std::string& text) {
        if (m_report && std::find(m_report->notes.begin(), m_report->notes.end(), text) == m_report->notes.end()) m_report->notes.push_back(text);
    }
    static std::vector<std::string> split(const std::string& path) {
        std::vector<std::string> all(1);
        for (const char c : path) if (c == '/') all.emplace_back(); else all.back() += c;
        return all;
    }
    // A slash and a colon in the name of a sheet are written otherwise in the name of its stream.
    static std::string plain(std::string name) { std::replace(name.begin(), name.end(), '\x02', '/'), std::replace(name.begin(), name.end(), '\x03', ':'); return name; }
    static std::string stored(const std::string& name) { std::string made = asUtf8(name); std::replace(made.begin(), made.end(), '/', '\x02'), std::replace(made.begin(), made.end(), ':', '\x03'); return made; }

    // Capture takes no notice of capital letters in the names of nets: one spelling for all, that of the supplies first.
    std::map<std::string, std::string> m_spelling;
    std::set<std::string> m_everywhere;   // the names supplies have, in small letters: such a net is one in all sheets
    std::string spelled(const std::string& name) { return name.empty() ? name : m_spelling.try_emplace(lowerCase(name), name).first->second; }
    bool everywhere(const std::string& name) const { return m_everywhere.count(lowerCase(name)) != 0; }

    Coord letters(int font) const {
        const int height = font > 0 && font <= static_cast<int>(m_names.fonts.size()) ? m_names.fonts[static_cast<std::size_t>(font) - 1] : 0;
        return height > 0 ? std::clamp<Coord>(height * kUnit * 9 / 10, 800'000, 20'000'000) : 1'800'000;
    }

    // ---- a folder of sheets ----

    // Its pages, the first with the others as sheets in it. `path`: the folders over it, for a design that holds itself.
    Schematic folder(const std::string& name, const orcad::Scope& uses, std::vector<std::string> path, bool top) {
        m_used.insert(name);
        const std::vector<orcad::Page>& pages = m_folders[name];
        const std::size_t use = ++m_uses[name];
        std::vector<std::pair<std::string, Schematic>> made;
        // The names off-page connectors carry from page to page. They are known in this use of the folder only: in one of
        // several they get its number.
        const bool several = pages.size() > 1;
        Folder here{use > 1 ? " " + std::to_string(use) : "", keyOf(name, use), several, top, {}};
        if (several) {
            std::map<std::string, std::set<const orcad::Page*>> on;
            for (const orcad::Page& page : pages) {
                for (const orcad::Sign& one : page.connectors) on[spelled(nameOf(one))].insert(&page);
                for (const orcad::Sign& one : page.ports) on[spelled(nameOf(one))].insert(&page);
            }
            for (const auto& [net, where] : on) if (where.size() > 1) here.shared.insert(net);
        }
        for (const orcad::Page& page : pages) made.push_back({words(page.name), sheetOf(page, uses, path, here)});
        return pagesTogether(std::move(made), false);
    }
    std::map<std::string, std::size_t> m_uses;
    // What the names that leave a use of a folder begin with in the list of nets.
    static std::string keyOf(const std::string& folder, std::size_t use) { return "leaves/" + folder + "/" + std::to_string(use) + "/"; }
    struct Folder { std::string mark, key; bool several, top; std::set<std::string> shared; };

    static std::string nameOf(const orcad::Sign& sign) {
        const auto said = sign.fields.find("Name");
        return busName(words(!trimmed(sign.name).empty() ? sign.name : said != sign.fields.end() ? said->second : sign.symbol));
    }

    // The nets of the pages of one folder, with the pins the file gives them. Those of the same name that leave their
    // page are one.
    class Joined {
    public:
        int net(const std::string& key, const std::string& name) {
            const auto [known, fresh] = m_index.try_emplace(key, static_cast<int>(m_parent.size()));
            if (fresh) m_parent.push_back(known->second), m_name.push_back(name), m_pins.emplace_back();
            return known->second;
        }
        void join(int a, int b) { m_parent[static_cast<std::size_t>(root(a))] = root(b); }
        void pin(int net, const std::string& reference, const std::string& number) { m_pins[static_cast<std::size_t>(net)].push_back({reference, number}); }
        std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> pins() {
            std::map<int, std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> all;
            for (std::size_t i = 0; i < m_parent.size(); ++i) {
                auto& into = all[root(static_cast<int>(i))];
                if (into.first.empty() || into.first[0] == 'N') into.first = m_name[i];
                into.second.insert(into.second.end(), m_pins[i].begin(), m_pins[i].end());
            }
            std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> made;
            for (auto& [index, one] : all) made.push_back(std::move(one));
            return made;
        }
    private:
        std::map<std::string, int> m_index;
        std::vector<int> m_parent;
        std::vector<std::string> m_name;
        std::vector<std::vector<std::pair<std::string, std::string>>> m_pins;
        int root(int i) { while (m_parent[static_cast<std::size_t>(i)] != i) i = m_parent[static_cast<std::size_t>(i)] = m_parent[static_cast<std::size_t>(m_parent[static_cast<std::size_t>(i)])]; return i; }
    };

    Joined m_joined;

    // ---- a sheet ----

    static bool touches(const orcad::Wire& wire, orcad::Spot p) { return onRun(at(p), at(wire.x1, wire.y1), at(wire.x2, wire.y2)); }

    // Where a supply, a port or a connector is joined: its pin, or the end of a wire of its name near by.
    orcad::Spot spotOf(const orcad::Page& page, const orcad::Sign& sign, const std::string& name) const {
        orcad::Spot spot{sign.x, sign.y};
        if (const auto known = m_symbols.find(sign.symbol); known != m_symbols.end()) {
            const orcad::Box& box = sign.box;
            const int wide = std::abs(box.x2 - box.x1), high = std::abs(box.y2 - box.y1);
            const orcad::Symbol* drawn = &known->second.front();
            for (const orcad::Symbol& one : known->second) {
                const int w = one.box.x2 - one.box.x1, h = one.box.y2 - one.box.y1;
                if ((sign.turn & 1 ? h : w) == wide && (sign.turn & 1 ? w : h) == high) { drawn = &one; break; }
            }
            if (!drawn->pins.empty()) spot = orcad::placed(sign.turn, drawn->box, {std::min(box.x1, box.x2), std::min(box.y1, box.y2)}, {drawn->pins[0].x, drawn->pins[0].y});
        }
        for (const orcad::Wire& wire : page.wires) if (touches(wire, spot)) return spot;
        for (const orcad::Part& part : page.parts) for (const orcad::PlacedPin& pin : part.pins) if (pin.x == spot.x && pin.y == spot.y) return spot;
        double best = 21 * 21;
        orcad::Spot nearest = spot;
        for (const orcad::Wire& wire : page.wires) {
            const auto net = page.nets.find(wire.net);
            if (net == page.nets.end() || lowerCase(words(net->second)) != lowerCase(name)) continue;
            for (const orcad::Spot end : {orcad::Spot{wire.x1, wire.y1}, orcad::Spot{wire.x2, wire.y2}}) {
                const double far = std::pow(end.x - spot.x, 2) + std::pow(end.y - spot.y, 2);
                if (far < best) best = far, nearest = end;
            }
        }
        return nearest;
    }

    // Moved to the end of a pin that stands where the file has it.
    static double misplaced(const orcad::Symbol& symbol, const orcad::Part& part) {
        double far = 0;
        for (std::size_t i = 0; i < part.pins.size(); ++i) {
            const orcad::Pin* pin = pinOf(symbol, part.pins[i], i);
            if (!pin) return 1e9;
            const orcad::Spot p = orcad::placed(part.turn, symbol.box, {part.x, part.y}, {pin->x, pin->y});
            far += std::abs(p.x - part.pins[i].x) + std::abs(p.y - part.pins[i].y);
        }
        return far;
    }
    static const orcad::Pin* pinOf(const orcad::Symbol& symbol, const orcad::PlacedPin& placed, std::size_t row) {
        if (placed.index == 0) return row < symbol.pins.size() ? &symbol.pins[row] : nullptr;
        for (const orcad::Pin& pin : symbol.pins) if (pin.place == std::abs(placed.index) - 1) return &pin;
        return nullptr;
    }
    static std::string pathOf(std::string path) { std::replace(path.begin(), path.end(), '\\', '/'); return lowerCase(path); }

    const orcad::Symbol* symbolOf(const orcad::Part& part) const {
        const auto known = m_symbols.find(part.symbol);
        if (known == m_symbols.end()) return nullptr;
        const auto said = part.fields.find("Source Library");
        const std::string library = pathOf(said != part.fields.end() && !said->second.empty() ? said->second : part.library);
        const orcad::Symbol* best = nullptr;
        double least = 1e18;
        for (const orcad::Symbol& one : known->second) {
            const double far = misplaced(one, part) + (pathOf(one.library) == library ? 0 : 0.5);
            if (far < least) least = far, best = &one;
        }
        return best;
    }
    const orcad::Package* packageOf(const orcad::Part& part) const {
        const auto said = part.fields.find("Source Package");
        const std::string name = said != part.fields.end() && !said->second.empty() ? said->second : !part.package.empty() ? part.package : part.symbol.substr(0, part.symbol.find('.'));
        const auto known = m_packages.find(name);
        if (known == m_packages.end()) return nullptr;
        const auto from = part.fields.find("Source Library");
        const std::string library = pathOf(from != part.fields.end() && !from->second.empty() ? from->second : part.library);
        const orcad::Package* best = nullptr;
        int most = -1;
        for (const orcad::Package& one : known->second) {
            int fits = 0;
            const std::size_t unit = static_cast<std::size_t>(part.unit);
            if (unit < one.devices.size()) {
                const orcad::Device& device = one.devices[unit];
                const auto used = std::count(device.unused.begin(), device.unused.end(), false);
                if (used == static_cast<std::ptrdiff_t>(part.pins.size())) fits += 4;
                if (std::any_of(device.numbers.begin(), device.numbers.end(), [](const std::string& number) { return !number.empty(); })) fits += 2;
            }
            if (pathOf(one.library) == library) fits += 1;
            if (fits > most) most = fits, best = &one;
        }
        return best;
    }

    SchSymbol partOf(const orcad::Page& page, const orcad::Part& part, const orcad::Scope& uses, const std::string& pageKey, std::vector<Point>& open) {
        SchSymbol made;
        const auto called = uses.references.find(part.id);
        made.reference = words(called != uses.references.end() ? called->second : part.reference);
        if (made.reference.empty()) made.reference = "U?";
        std::map<std::string, std::string> fields = part.fields;
        const orcad::Symbol* drawn = symbolOf(part);
        const orcad::Package* package = packageOf(part);
        if (package) for (const auto& [key, value] : package->fields) fields.try_emplace(key, value);
        if (const auto own = uses.fields.find(part.id); own != uses.fields.end()) for (const auto& [key, value] : own->second) if (!value.empty()) fields[key] = value;
        made.value = words(part.value);
        if (package) made.footprint = words(package->footprint);
        static const std::set<std::string> kept = {"part reference", "reference", "name", "graphic", "implementation", "implementation type", "implementation path", "source library", "source package", "source part", "power pins visible", "color", "designator", "id", "primitive"};
        for (const auto& [key, value] : fields) {
            const std::string name = lowerCase(words(key)), said = words(value);
            if (said.empty() || kept.count(name)) continue;
            if (name == "value") made.value = said;
            else if (name == "pcb footprint") made.footprint = said;
            else made.fields[name == "part number" || name == "manufacturer part number" || name == "manufacturer_part_number" || name == "mfr part number" || name == "mfg part number" ? "mpn" : name == "mfr" || name == "mfg" ? "manufacturer" : name] = said;
        }
        if (made.value.empty()) made.value = words(part.package);
        const std::string placing = lowerCase(made.value);
        made.doNotPlace = placing == "dnp" || placing == "dni" || placing == "dnf";

        SymbolDef& symbol = made.symbol;
        symbol.name = words(part.package.empty() ? part.symbol.substr(0, part.symbol.find('.')) : part.package);
        symbol.prefix = package && !trimmed(package->prefix).empty() ? words(package->prefix) : prefixOfReference(made.reference);
        symbol.footprint = made.footprint;
        made.unit = part.unit + 1;
        if (package) symbol.units = std::max(1, static_cast<int>(package->devices.size()));
        if (made.unit > symbol.units) symbol.units = made.unit;
        const orcad::Device* device = package && static_cast<std::size_t>(part.unit) < package->devices.size() ? &package->devices[static_cast<std::size_t>(part.unit)] : nullptr;

        orcad::Symbol stand;   // in place of one the file has not
        if (!drawn || (drawn->pins.empty() && !part.pins.empty())) {
            for (std::size_t i = 0; i < part.pins.size(); ++i) {
                orcad::Pin pin;
                pin.place = part.pins[i].index != 0 ? std::abs(part.pins[i].index) - 1 : static_cast<int>(i);
                pin.x = pin.bodyX = part.pins[i].x - part.x, pin.y = pin.bodyY = part.pins[i].y - part.y;
                stand.pins.push_back(pin);
            }
            note("The drawing of some parts is not in the file; a box with the pins its wires go to stands in for it: " + made.reference);
        }
        const bool boxed = !stand.pins.empty();
        const orcad::Symbol& face = boxed || !drawn ? stand : *drawn;
        const int turn = boxed ? 0 : part.turn;
        made.rotation = (turn & 3) * 90, made.mirror = (turn & 4) != 0;
        made.position = at(orcad::placed(turn, face.box, {part.x, part.y}, {0, 0}));
        if (face.flags >= 0) symbol.hidePinNames = (face.flags & 1) == 0, symbol.hidePinNumbers = (face.flags & 4) != 0;

        const auto placedOf = [&](const orcad::Pin& pin) -> const orcad::PlacedPin* {
            for (std::size_t i = 0; i < part.pins.size(); ++i) if (pinOf(face, part.pins[i], i) == &pin) return &part.pins[i];
            return nullptr;
        };
        const bool numbered = device && std::any_of(device->numbers.begin(), device->numbers.end(), [](const std::string& number) { return !number.empty(); });
        for (const orcad::Pin& pin : face.pins) {
            const std::size_t place = static_cast<std::size_t>(std::max(0, pin.place));
            if (device && place < device->unused.size() && device->unused[place]) continue;
            SymbolPin into;
            into.name = pinName(pin.name);
            into.number = numbered && place < device->numbers.size() ? words(device->numbers[place]) : "";
            if (into.number.empty()) into.number = numbered || pin.name.empty() ? std::to_string(place + 1) : words(pin.name);
            into.at = at(pin.x, pin.y);
            const Point body = at(pin.bodyX, pin.bodyY);
            const Coord dx = body.x - into.at.x, dy = body.y - into.at.y;
            into.length = std::max(std::abs(dx), std::abs(dy));
            const bool hidden = into.length == 0 && (pin.bits & 0x80) != 0;
            if (into.length > 0) into.angle = std::abs(dx) >= std::abs(dy) ? (dx > 0 ? 0 : 180) : dy > 0 ? 90 : 270;
            else {   // right at the body: towards its middle
                const int left = std::abs(pin.x - face.box.x1), right = std::abs(face.box.x2 - pin.x), over = std::abs(pin.y - face.box.y1), under = std::abs(face.box.y2 - pin.y);
                const int least = std::min({left, right, over, under});
                into.angle = least == left ? 0 : least == right ? 180 : least == over ? 270 : 90;
            }
            into.type = typeOf(pin.type), into.hidden = hidden;
            if (const orcad::PlacedPin* there = placedOf(pin)) {
                // Where the file has it is where its wire ends, whatever the drawing says.
                const Point wanted = at(there->x, there->y);
                if (const Point now = pinPosition(made, into); now != wanted) {
                    into.at = inSymbol(made, wanted);
                    if (!boxed) into.length = 0;
                }
                if (there->index < 0 && there->wire == 0 && there->net == 0) open.push_back(wanted);
                std::uint32_t net = there->net;
                for (const orcad::Wire& wire : page.wires) if (!wire.bus && (wire.id == there->wire || wire.net == there->net) && touches(wire, {there->x, there->y})) net = wire.net;
                const auto known = page.nets.find(net);
                if (net != 0 && known != page.nets.end() && (there->index >= 0 || there->wire != 0)) {
                    const std::string name = spelled(words(known->second));
                    const int own = m_joined.net(pageKey + std::to_string(net), name);
                    m_joined.pin(own, made.reference, into.number);
                    if (everywhere(name)) m_joined.join(own, m_joined.net("supply/" + name, name));
                }
            }
            symbol.pins.push_back(std::move(into));
        }
        if (boxed) boxRound(symbol);
        const Drawing drawing = drawingOf(face.drawn, false);
        symbol.graphics.insert(symbol.graphics.end(), drawing.lines.begin(), drawing.lines.end());
        for (const orcad::Drawn* text : drawing.texts) {
            SymbolGraphic graphic;
            graphic.kind = SymbolGraphic::Kind::Text, graphic.text = words(text->text);
            const Point a = at(text->x1, text->y1), b = at(text->x2, text->y2);
            graphic.a = {(a.x + b.x) / 2, (a.y + b.y) / 2}, graphic.radius = letters(text->font);
            symbol.graphics.push_back(graphic);
        }
        if (!drawing.pictures.empty()) note("Pictures in symbols were left out.");

        const SymbolTexts usual = symbolTexts(made);
        made.hideReference = made.hideValue = true;
        for (const orcad::Shown& one : part.shown) {
            const std::string name = lowerCase(one.name);
            const bool reference = name == "part reference" || name == "reference", value = name == "value";
            if ((!reference && !value) || !one.visible()) continue;
            const Coord size = letters(one.font);
            Point p = at(part.x + one.x, part.y + one.y);
            p.y -= size * 3 / 4;   // the file has the upper left corner
            const std::string text = reference ? referenceText(made) : made.value;
            if (reference) made.hideReference = false, made.referenceShift = one.turn % 2 == 0 ? shiftOfText(p, -1, text, usual.reference, usual.centred) : Point{p.x - usual.reference.x, p.y - usual.reference.y};
            else made.hideValue = false, made.valueShift = one.turn % 2 == 0 ? shiftOfText(p, -1, text, usual.value, usual.centred) : Point{p.x - usual.value.x, p.y - usual.value.y};
        }
        return made;
    }

    // A point of the sheet as the symbol has it.
    static Point inSymbol(const SchSymbol& symbol, Point p) {
        Point d{p.x - symbol.position.x, p.y - symbol.position.y};
        for (int turn = symbol.rotation; turn > 0; turn -= 90) d = {d.y, -d.x};
        return symbol.mirror ? Point{-d.x, d.y} : d;
    }
    static void boxRound(SymbolDef& symbol) {
        if (symbol.pins.empty()) return;
        Point low = symbol.pins[0].at, high = low;
        for (const SymbolPin& pin : symbol.pins) low = {std::min(low.x, pin.at.x), std::min(low.y, pin.at.y)}, high = {std::max(high.x, pin.at.x), std::max(high.y, pin.at.y)};
        const Coord length = std::min<Coord>(std::max(high.x - low.x, high.y - low.y) / 4, kSchematicGrid);
        const bool wide = high.x - low.x > 2 * length, tall = high.y - low.y > 2 * length;
        const Point a{wide ? low.x + length : low.x - kSchematicGrid / 2, tall && !wide ? low.y + length : low.y - kSchematicGrid / 2};
        const Point b{wide ? high.x - length : high.x + kSchematicGrid / 2, tall && !wide ? high.y - length : high.y + kSchematicGrid / 2};
        for (SymbolPin& pin : symbol.pins) {
            pin.length = length;
            pin.angle = wide ? (pin.at.x <= a.x ? 0 : pin.at.x >= b.x ? 180 : pin.at.y <= low.y ? 90 : 270) : pin.at.y <= a.y ? 90 : 270;
        }
        symbol.graphics.push_back(boxOf(a, b));
    }

    Schematic sheetOf(const orcad::Page& page, const orcad::Scope& uses, const std::vector<std::string>& path, const Folder& here) {
        NamedPage made;
        Schematic& sheet = made.sheet;
        const std::string pageKey = here.key + std::to_string(&page - m_folders[path.back()].data()) + "/";
        const auto netName = [&](std::uint32_t id) { const auto known = page.nets.find(id); return known == page.nets.end() ? std::string() : spelled(words(known->second)); };

        std::set<std::pair<Coord, Coord>> named;
        for (const orcad::Wire& wire : page.wires) {
            made.wire(at(wire.x1, wire.y1), at(wire.x2, wire.y2), wire.bus ? "" : netName(wire.net), wire.bus);
            for (const orcad::Alias& alias : wire.aliases) {
                const std::string name = spelled(wire.bus ? busName(words(alias.name)) : words(alias.name));
                if (name.empty()) continue;
                // Its place in the file is that of the letters; the name belongs to the wire.
                const Point a = at(wire.x1, wire.y1), b = at(wire.x2, wire.y2), p = at(alias.x, alias.y);
                const Point on = a.x == b.x ? Point{a.x, std::clamp(p.y, std::min(a.y, b.y), std::max(a.y, b.y))} : a.y == b.y ? Point{std::clamp(p.x, std::min(a.x, b.x), std::max(a.x, b.x)), a.y} : a;
                if (named.insert({on.x, on.y}).second) sheet.labels.push_back({name, on, everywhere(name), false, LabelShape::Bidirectional, a.x == b.x ? 90 : 0});
            }
        }
        // Where wires of one net meet: a wire that ends on another, or several ends.
        std::vector<Point> ends;
        for (const orcad::Wire& wire : page.wires) if (!wire.bus) ends.push_back(at(wire.x1, wire.y1)), ends.push_back(at(wire.x2, wire.y2));
        for (const orcad::Entry& entry : page.entries) {
            const Point a = at(entry.x1, entry.y1), b = at(entry.x2, entry.y2);
            sheet.drawings.push_back(lineOf(a, b));
        }

        for (const orcad::Part& part : page.parts) sheet.symbols.push_back(partOf(page, part, uses, pageKey, sheet.noConnects));

        for (const orcad::Sign& sign : page.supplies) {
            const std::string name = spelled(nameOf(sign));
            const orcad::Spot spot = spotOf(page, sign, name);
            supply(sheet, sign, name, at(spot));
            made.known.push_back({at(spot), name});
            // The net of a wire at a supply may have another name, when several supplies are joined: no label is needed.
            for (const orcad::Wire& wire : page.wires) if (!wire.bus && touches(wire, spot)) made.known.push_back({at(spot), netName(wire.net)});
            for (const orcad::Wire& wire : page.wires) if (!wire.bus && touches(wire, spot)) m_joined.join(m_joined.net(pageKey + std::to_string(wire.net), netName(wire.net)), m_joined.net("supply/" + name, name));
            for (const orcad::Part& part : page.parts) for (const orcad::PlacedPin& pin : part.pins) if (pin.net != 0 && pin.x == spot.x && pin.y == spot.y) m_joined.join(m_joined.net(pageKey + std::to_string(pin.net), netName(pin.net)), m_joined.net("supply/" + name, name));
        }
        const auto leaving = [&](const orcad::Sign& sign, bool port) {
            const std::string name = spelled(nameOf(sign));
            if (name.empty()) return;
            const orcad::Spot spot = spotOf(page, sign, name);
            const std::string looks = lowerCase(sign.symbol);
            const LabelShape shape = looks.find("both") != std::string::npos ? LabelShape::Bidirectional : looks.find("left") != std::string::npos ? LabelShape::Input : looks.find("right") != std::string::npos ? LabelShape::Output : LabelShape::Bidirectional;
            const bool shared = here.shared.count(name) != 0;
            if (port && !here.top) sheet.labels.push_back({name, at(spot), false, true, shape});
            if (!port || here.top || (shared && here.several)) sheet.labels.push_back({here.top ? name : name + " (" + words(m_folders[path.back()].front().name) + here.mark + ")", at(spot), true, false, shape});
            made.known.push_back({at(spot), name});
            for (const orcad::Wire& wire : page.wires) if (!wire.bus && touches(wire, spot)) m_joined.join(m_joined.net(pageKey + std::to_string(wire.net), netName(wire.net)), m_joined.net(here.key + name, name));
        };
        for (const orcad::Sign& sign : page.ports) leaving(sign, true);
        for (const orcad::Sign& sign : page.connectors) leaving(sign, false);

        for (const orcad::Block& block : page.blocks) box(page, sheet, block, uses, path, pageKey);
        for (const orcad::Sign& sign : page.drawings) drawn(sheet, sign);
        for (const orcad::Sign& sign : page.titles) title(sheet, sign);

        // A dot only where the net is the same: in Capture wires that cross are joined at a dot, which the file does not
        // keep, but wires without one are of other nets.
        for (const Point end : ends) {
            std::set<std::string> nets;
            for (std::size_t i = 0; i < sheet.wires.size(); ++i) if (!sheet.wires[i].bus && onRun(end, sheet.wires[i].a, sheet.wires[i].b)) nets.insert(made.nets[i]);
            if (nets.size() == 1) made.dot(end);
        }
        std::vector<NamedPage> one;
        one.push_back(std::move(made));
        nameNets(one, [](const std::string& name) { return name.size() > 1 && name[0] == 'N' && std::all_of(name.begin() + 1, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; }); });
        for (SchLabel& label : one.front().sheet.labels) if (!label.hierarchical && everywhere(label.net)) label.global = true;
        return std::move(one.front().sheet);
    }

    void supply(Schematic& sheet, const orcad::Sign& sign, const std::string& name, Point spot) {
        SchSymbol placed;
        const auto known = m_symbols.find(sign.symbol);
        const orcad::Symbol* face = known == m_symbols.end() || known->second.front().pins.empty() ? nullptr : &known->second.front();
        if (face) {
            placed.symbol.name = words(sign.symbol), placed.symbol.value = name;
            SymbolPin pin;
            const orcad::Pin& from = face->pins.front();
            pin.number = "1", pin.at = at(from.x, from.y);
            const Point body = at(from.bodyX, from.bodyY);
            const Coord dx = body.x - pin.at.x, dy = body.y - pin.at.y;
            pin.length = std::max(std::abs(dx), std::abs(dy)), pin.angle = std::abs(dx) > std::abs(dy) ? (dx > 0 ? 0 : 180) : dy >= 0 ? 90 : 270;
            placed.symbol.pins.push_back(pin);
            placed.symbol.graphics = drawingOf(face->drawn, false).lines;
            placed.rotation = (sign.turn & 3) * 90, placed.mirror = (sign.turn & 4) != 0;
        } else {
            const std::string low = lowerCase(name + sign.symbol);
            placed.symbol = builtinSymbols().at(low.find("gnd") != std::string::npos || low.find("vss") != std::string::npos ? "GND" : "PWR");
        }
        placed.symbol.power = true, placed.symbol.prefix = "#PWR", placed.symbol.pins.front().type = PinType::PowerIn, placed.symbol.pins.front().name.clear();
        const Point now = pinPosition(placed, placed.symbol.pins.front());
        placed.position = {spot.x - now.x, spot.y - now.y};
        placed.reference = "#PWR" + std::to_string(++m_supplies), placed.hideReference = true, placed.value = name;
        sheet.symbols.push_back(std::move(placed));
    }

    void box(const orcad::Page& page, Schematic& sheet, const orcad::Block& block, const orcad::Scope& uses, const std::vector<std::string>& path, const std::string& pageKey) {
        SchSheetBox made;
        const orcad::Scope::Child* use = nullptr;
        for (const orcad::Scope::Child& one : uses.children) if (one.block == block.id) use = &one;
        std::string child = use ? use->folder : "";
        if (const auto said = block.fields.find("Implementation"); child.empty() && said != block.fields.end()) child = said->second;
        const auto called = uses.references.find(block.id);
        made.name = words(called != uses.references.end() ? called->second : block.reference);
        if (made.name.empty()) made.name = words(child);
        if (made.name.empty()) made.name = "Sheet";
        const std::string stem = made.name;
        for (int n = 2; std::any_of(sheet.boxes.begin(), sheet.boxes.end(), [&](const SchSheetBox& other) { return other.name == made.name; }); ++n) made.name = stem + " " + std::to_string(n);
        made.position = at(block.x, block.y + block.height), made.width = std::max(1, block.width) * kUnit, made.height = std::max(1, block.height) * kUnit;
        for (const orcad::Block::Gate& pin : block.pins) made.pins.push_back({spelled(busName(words(pin.name))), at(pin.x, pin.y), shapeOfPin(pin.type)});
        const int index = sheet.addSheet(made);
        const std::string key = lowerCase(child);
        if (!m_folders.count(key) || m_folders[key].empty()) {
            note("The sheet of a block is not in the file; it came over empty: " + made.name);
            return;
        }
        if (std::find(path.begin(), path.end(), key) != path.end()) {
            note("A sheet that holds itself was left out: " + made.name);
            return;
        }
        // The nets on both sides of its pins are one; of a bus each of its signals, in the order of the names.
        const std::string inside = keyOf(key, m_uses[key] + 1);
        std::map<std::string, std::uint32_t> numbers;
        for (const auto& [number, name] : page.nets) numbers.emplace(spelled(words(name)), number);
        for (const orcad::Block::Gate& pin : block.pins) {
            const std::string name = spelled(busName(words(pin.name)));
            const std::vector<std::string> inner = signalsOf(name);
            for (const orcad::Wire& wire : page.wires) {
                if (!touches(wire, {pin.x, pin.y})) continue;
                if (!wire.bus) { m_joined.join(m_joined.net(pageKey + std::to_string(wire.net), spelled(words(page.nets.count(wire.net) ? page.nets.at(wire.net) : ""))), m_joined.net(inside + name, name)); continue; }
                const auto said = page.nets.find(wire.net);
                const std::vector<std::string> outer = signalsOf(busName(words(said == page.nets.end() ? "" : said->second)));
                if (outer.size() != inner.size()) continue;
                for (std::size_t i = 0; i < inner.size(); ++i) {
                    const std::string one = spelled(outer[i]);
                    if (numbers.count(one)) m_joined.join(m_joined.net(pageKey + std::to_string(numbers[one]), one), m_joined.net(inside + spelled(inner[i]), inner[i]));
                }
            }
        }
        std::vector<std::string> deeper = path;
        deeper.push_back(key);
        Schematic inner = folder(key, use ? use->scope : orcad::Scope{}, std::move(deeper), false);
        sheet.children[static_cast<std::size_t>(index)] = std::move(inner);
    }

    // What is drawn on the sheet by itself.
    void drawn(Schematic& sheet, const orcad::Sign& sign) {
        const Drawing drawing = drawingOf(sign.drawn, true);
        sheet.drawings.insert(sheet.drawings.end(), drawing.lines.begin(), drawing.lines.end());
        for (const orcad::Drawn* text : drawing.texts) {
            const Point corner = at(std::min(text->x1, text->x2), std::min(text->y1, text->y2));
            sheet.texts.push_back(noteOf(words(text->text), corner, letters(text->font), (sign.turn & 3) * 90, -1, 1));
        }
        for (const orcad::Drawn* picture : drawing.pictures) {
            std::string data = picture->ole ? inOle(picture->text) : picture->text;
            if (imageFormat(data).empty()) data = pngOf(data);
            const Point a = at(std::min(picture->x1, picture->x2), std::max(picture->y1, picture->y2)), b = at(std::max(picture->x1, picture->x2), std::min(picture->y1, picture->y2));
            if (data.empty() || a.x >= b.x || a.y >= b.y) {
                note("A picture on the sheet was left out: it is not in the file, or no PNG or JPEG.");
                continue;
            }
            sheet.images.push_back({a, b.x - a.x, b.y - a.y, std::move(data)});
        }
    }
    // A picture another program keeps in the sheet: a PNG, a JPEG or a bitmap somewhere in its bytes.
    static std::string inOle(const std::string& bytes) {
        std::vector<std::string> all;
        for (auto& [name, content] : readCompoundFile(bytes)) all.push_back(content);
        all.push_back(bytes);
        for (const std::string& one : all) {
            if (const std::size_t from = one.find("\x89PNG\r\n\x1A\n"); from != std::string::npos) {
                const std::size_t end = one.find("IEND", from);
                if (end != std::string::npos && end + 8 <= one.size()) return one.substr(from, end + 8 - from);
            }
            if (const std::size_t from = one.find("\xFF\xD8\xFF"); from != std::string::npos) {
                const std::size_t end = one.rfind("\xFF\xD9");
                if (end != std::string::npos && end > from) return one.substr(from, end + 2 - from);
            }
            for (std::size_t from = one.find("BM"); from != std::string::npos; from = one.find("BM", from + 1)) if (std::string made = pngOf(one.substr(from)); !made.empty()) return made;
        }
        return {};
    }

    void title(Schematic& sheet, const orcad::Sign& sign) {
        const auto said = [&](const char* name) { const auto found = sign.fields.find(name); return found == sign.fields.end() ? std::string() : words(found->second); };
        SheetInfo& info = sheet.sheet;
        if (const std::string text = said("Title"); !text.empty() && info.title.empty()) info.title = text;
        if (info.number.empty()) info.number = said("Doc");
        if (info.revision.empty()) info.revision = said("RevCode");
        if (info.date.empty()) info.date = said("Page Modify Date");
        if (info.company.empty()) info.company = said("OrgName");
    }
};

}  // namespace

bool isOrcadSchematic(const std::string& bytes) {
    if (bytes.rfind("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 0) != 0) return false;
    const std::map<std::string, std::string> streams = readCompoundFile(bytes);
    const auto library = streams.find("Library");
    return library != streams.end() && std::any_of(streams.begin(), streams.end(), [](const auto& one) { return one.first.rfind("Views/", 0) == 0; });
}

Schematic importOrcadSchematic(const std::string& bytes, KicadProjectReport* report) { return Capture(bytes, report).read(); }

Board importCadenceProject(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    const std::string bytes = readTextFile(path);
    const bool laid = isAllegroBoard(bytes.substr(0, 512));
    if (!laid && !isOrcadSchematic(bytes)) throw std::runtime_error("This is no design of OrCAD Capture");
    Board board;
    board.name = file.stem().string();
    if (laid) importAllegroBoard(bytes, board, report);
    else board.schematic = importOrcadSchematic(bytes, report);
    std::error_code error;
    for (const fs::directory_entry& one : fs::directory_iterator(folder, error)) {
        if (!one.is_regular_file(error) || lowerCase(one.path().stem().string()) != lowerCase(file.stem().string()) || lowerCase(one.path().extension().string()) != (laid ? ".dsn" : ".brd")) continue;
        try {
            const std::string other = readTextFile(one.path().string());
            if (laid && isOrcadSchematic(other)) {
                board.schematic = importOrcadSchematic(other, report);
            } else if (!laid && isAllegroBoard(other.substr(0, 512))) {
                Board made;
                made.name = board.name;
                importAllegroBoard(other, made, report);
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
