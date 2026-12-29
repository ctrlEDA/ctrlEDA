#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ctrleda/core/Checked.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/SheetLayout.h"

namespace ctrleda::io {

// What the readers of schematics of other programs have in common.

// The letters a reference begins with: "R" of "R12". A reference without any gives "U".
inline std::string prefixOfReference(const std::string& reference) {
    std::string prefix;
    for (const char c : reference) {
        if (!std::isalpha(static_cast<unsigned char>(c)) && c != '_') break;
        prefix += c;
    }
    return prefix.empty() ? "U" : prefix;
}

inline std::string lowerCase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// A line, a rectangle, a circle and an arc (degrees, counter-clockwise from the right) of a drawing.
inline core::SymbolGraphic lineOf(core::Point a, core::Point b) {
    core::SymbolGraphic made;
    made.a = a, made.b = b, made.stroke = core::SymbolGraphic::Stroke::Solid;
    return made;
}
inline core::SymbolGraphic boxOf(core::Point a, core::Point b, bool filled = false) {
    core::SymbolGraphic made = lineOf(a, b);
    made.kind = core::SymbolGraphic::Kind::Rect, made.filled = filled;
    return made;
}
inline core::SymbolGraphic circleOf(core::Point centre, core::Coord radius, bool filled = false) {
    core::SymbolGraphic made = lineOf(centre, centre);
    made.kind = core::SymbolGraphic::Kind::Circle, made.radius = radius, made.filled = filled;
    return made;
}
inline core::SymbolGraphic arcOf(core::Point centre, double radius, double start, double sweep) {
    if (std::abs(sweep) >= 359.99) return circleOf(centre, static_cast<core::Coord>(std::llround(radius)));
    const auto at = [&](double degrees) {
        const double angle = degrees * 3.14159265358979323846 / 180;
        return core::Point{centre.x + static_cast<core::Coord>(std::llround(radius * std::cos(angle))), centre.y + static_cast<core::Coord>(std::llround(radius * std::sin(angle)))};
    };
    core::SymbolGraphic made = lineOf(at(start), at(start + sweep));
    if (made.a == made.b) return made;
    made.kind = core::SymbolGraphic::Kind::Arc, made.radius = core::arcBow(made.a, made.b, at(start + sweep / 2));
    return made;
}
inline core::SymbolGraphic shapeOf(std::vector<core::Point> points, bool filled) {
    core::SymbolGraphic made;
    made.kind = core::SymbolGraphic::Kind::Polygon, made.points = std::move(points), made.filled = filled, made.stroke = core::SymbolGraphic::Stroke::Solid;
    return made;
}

// Where a text stands in the file (align: -1 its left end there, 0 its middle, 1 its right end), as the shift from
// where a part has its reference or value otherwise.
inline core::Point shiftOfText(core::Point wanted, int align, const std::string& text, core::Point usual, bool centred) {
    constexpr double size = 1'500'000;
    const core::Coord width = static_cast<core::Coord>(std::llround(0.6 * size * static_cast<double>(text.size())));
    const core::Coord start = wanted.x - width * (align + 1) / 2;
    return {(centred ? start + width / 2 : start) - usual.x, wanted.y - usual.y};
}

// A note put so that the point `at` is its corner, the middle of an edge or its middle: across -1 left, 0 middle,
// 1 right; up -1 the foot of its last line, 0 the middle, 1 the top of its first.
inline core::SchText noteOf(const std::string& text, core::Point at, core::Coord size, int rotation, int across, int up) {
    core::SchText note;
    note.text = text, note.at = at, note.size = size, note.rotation = ((rotation % 180) + 180) % 180 == 90 ? 90 : 0;
    // Upside down reads as upright from the other end.
    if (((rotation % 360) + 360) % 360 >= 180) across = -across, up = -up;
    const auto [low, high] = core::noteRoom(note);
    const core::Coord wide = note.rotation == 90 ? high.y - low.y : high.x - low.x;
    const core::Coord lines = static_cast<core::Coord>(core::linesOf(text).size());
    const core::Coord step = static_cast<core::Coord>(core::kLineSpacing * static_cast<double>(size)), letter = size * 3 / 4;
    const core::Coord along = -wide * (across + 1) / 2;
    const core::Coord foot = (lines - 1) * step;   // of the last line under the first
    const core::Coord rise = up < 0 ? foot : up == 0 ? (foot - letter) / 2 : -letter;
    note.at = note.rotation == 90 ? core::Point{at.x - rise, at.y + along} : core::Point{at.x + along, at.y + rise};
    return note;
}

// A pin is a mere point here. A line that ends in it is drawn as the pin; else it points to the middle of the drawing.
inline void leadOf(core::SymbolDef& symbol, core::SymbolPin& pin) {
    const auto way = [](core::Point from, core::Point to) { return std::abs(to.x - from.x) >= std::abs(to.y - from.y) ? (to.x >= from.x ? 0 : 180) : to.y >= from.y ? 90 : 270; };
    for (std::size_t i = 0; i < symbol.graphics.size(); ++i) {
        const core::SymbolGraphic& one = symbol.graphics[i];
        if (one.kind != core::SymbolGraphic::Kind::Line || (one.a != pin.at && one.b != pin.at) || (one.a.x != one.b.x && one.a.y != one.b.y)) continue;
        const core::Point end = one.a == pin.at ? one.b : one.a;
        pin.angle = way(pin.at, end), pin.length = std::abs(end.x - pin.at.x) + std::abs(end.y - pin.at.y);
        symbol.graphics.erase(symbol.graphics.begin() + static_cast<std::ptrdiff_t>(i));
        return;
    }
    bool any = false;
    core::Point low, high;
    for (const core::SymbolGraphic& one : symbol.graphics) for (core::Point p : core::graphicCorners(one)) {
        if (!any) low = high = p, any = true;
        low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    }
    if (!any) return;
    // On an edge of the drawing it looks inwards from there.
    if (pin.at.x <= low.x) pin.angle = 0;
    else if (pin.at.x >= high.x) pin.angle = 180;
    else if (pin.at.y <= low.y) pin.angle = 90;
    else if (pin.at.y >= high.y) pin.angle = 270;
    else pin.angle = way(pin.at, {(low.x + high.x) / 2, (low.y + high.y) / 2});
}

// Parts with one reference are the units of one part.
inline void joinUnits(core::Schematic& root) {
    std::map<std::string, std::vector<core::SchSymbol*>> parts;
    const std::function<void(core::Schematic&)> walk = [&](core::Schematic& sheet) {
        for (core::SchSymbol& symbol : sheet.symbols) {
            if (!symbol.symbol.power && !symbol.reference.empty() && symbol.reference.back() != '?') parts[symbol.reference].push_back(&symbol);
        }
        for (core::Schematic& child : sheet.children) walk(child);
    };
    walk(root);
    for (auto& [reference, all] : parts) {
        const int said = std::max_element(all.begin(), all.end(), [](const auto* a, const auto* b) { return a->symbol.units < b->symbol.units; })[0]->symbol.units;
        if (all.size() < 2 && said < 2) continue;
        std::set<int> taken;
        bool clash = false;
        for (const core::SchSymbol* one : all) clash = clash || one->unit < 1 || !taken.insert(one->unit).second;
        int next = 0;
        const int units = std::max({said, static_cast<int>(all.size()), taken.empty() ? 1 : *taken.rbegin()});
        for (core::SchSymbol* one : all) {
            if (clash) one->unit = ++next;
            one->symbol.units = units;
            for (core::SymbolPin& pin : one->symbol.pins) pin.unit = one->unit;
            for (core::SymbolGraphic& graphic : one->symbol.graphics) graphic.unit = one->unit;
        }
    }
}

// Whether a point lies on a line, its ends included.
inline bool onRun(core::Point p, core::Point a, core::Point b) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) && p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y) &&
           std::abs(static_cast<double>(p.x - a.x) * static_cast<double>(b.y - a.y) - static_cast<double>(p.y - a.y) * static_cast<double>(b.x - a.x)) <= 1e3 * (std::abs(static_cast<double>(b.x - a.x)) + std::abs(static_cast<double>(b.y - a.y)));
}

// A page as such a file gives it: the drawing, and for each of its wires the net the file says it is of.
struct NamedPage {
    std::string name;
    core::Schematic sheet;
    std::vector<std::string> nets;   // beside sheet.wires
    std::vector<std::pair<core::Point, std::string>> known;   // where a supply symbol names a net already

    void wire(core::Point a, core::Point b, const std::string& net, bool bus = false) {
        if (a == b) return;
        sheet.wires.push_back({a, b, bus});
        nets.push_back(net);
    }
    // A dot: the wires through it meet there. (Here wires join where one of them ends.)
    void dot(core::Point p) {
        for (std::size_t i = 0, all = sheet.wires.size(); i < all; ++i) {
            const core::SchWire wire = sheet.wires[i];
            if (wire.bus || p == wire.a || p == wire.b || !onRun(p, wire.a, wire.b)) continue;
            sheet.wires[i].b = p;
            sheet.wires.push_back({p, wire.b});
            nets.push_back(std::string(nets[i]));
        }
    }
};

// Pieces of one net that no wire joins get its name, known on all pages when it is on several. A name the program made
// up by itself (`automatic`) is written only where it is needed for that.
inline void nameNets(std::vector<NamedPage>& pages, const std::function<bool(const std::string&)>& automatic) {
    struct Piece { std::size_t page; core::Point at; bool named; };
    std::map<std::string, std::vector<Piece>> pieces;
    for (std::size_t p = 0; p < pages.size(); ++p) {
        const NamedPage& page = pages[p];
        std::map<std::string, std::vector<std::size_t>> of;
        for (std::size_t i = 0; i < page.sheet.wires.size(); ++i) if (!page.sheet.wires[i].bus && !page.nets[i].empty()) of[page.nets[i]].push_back(i);
        for (const auto& [net, wires] : of) {
            std::vector<char> seen(wires.size(), 0);
            for (std::size_t first = 0; first < wires.size(); ++first) {
                if (seen[first]) continue;
                std::vector<std::size_t> open{first};
                seen[first] = 1;
                bool named = false;
                while (!open.empty()) {
                    const core::SchWire& a = page.sheet.wires[wires[open.back()]];
                    open.pop_back();
                    for (const core::SchLabel& label : page.sheet.labels) named = named || (label.net == net && onRun(label.at, a.a, a.b));
                    for (const auto& [at, name] : page.known) named = named || (name == net && onRun(at, a.a, a.b));
                    for (std::size_t k = 0; k < wires.size(); ++k) {
                        const core::SchWire& b = page.sheet.wires[wires[k]];
                        if (seen[k] || !(onRun(a.a, b.a, b.b) || onRun(a.b, b.a, b.b) || onRun(b.a, a.a, a.b) || onRun(b.b, a.a, a.b))) continue;
                        seen[k] = 1, open.push_back(k);
                    }
                }
                pieces[net].push_back({p, page.sheet.wires[wires[first]].a, named});
            }
        }
    }
    for (const auto& [net, all] : pieces) {
        std::set<std::size_t> on;
        for (const Piece& piece : all) on.insert(piece.page);
        for (const Piece& piece : all) {
            if (piece.named || (all.size() == 1 && automatic(net))) continue;
            pages[piece.page].sheet.labels.push_back({net, piece.at, on.size() > 1});
        }
    }
}

// Compares the nets of the drawing with those the file lists (name -> reference and pin number), and says what is not
// the same. Pins no net of the file has are not looked at.
inline void compareNets(const core::Schematic& made, const std::map<std::string, std::vector<std::pair<std::string, std::string>>>& listed, const std::function<void(const std::string&)>& note) {
    std::map<std::pair<std::string, std::string>, int> found;
    const core::SchConnectivity all = core::findSchematicNets(made);
    for (std::size_t i = 0; i < all.nets.size(); ++i) for (const auto& pin : all.nets[i].pins) found[pin] = static_cast<int>(i);
    // A pin alone on its net, with a wire that leads nowhere, is on no net of ours: it only has to be drawn.
    std::set<std::pair<std::string, std::string>> drawn;
    const auto look = [&](auto&& self, const core::Schematic& sheet) -> void {
        for (const core::SchSymbol& part : sheet.symbols) for (const core::SymbolPin& pin : part.symbol.pins) drawn.insert({part.reference, pin.number});
        for (const core::Schematic& under : sheet.children) self(self, under);
    };
    look(look, made);
    std::map<int, std::string> taken;
    std::vector<std::string> other;
    for (const auto& [name, pins] : listed) {
        int net = -1;
        bool same = true;
        for (const auto& pin : pins) {
            const auto known = found.find(pin);
            if (known == found.end()) { same = same && pins.size() == 1 && drawn.count(pin) > 0; continue; }
            if (net < 0) net = known->second;
            same = same && net == known->second;
        }
        if (net >= 0 && !taken.emplace(net, name).second) same = false;
        if (!same) other.push_back(name);
    }
    if (other.empty()) return;
    std::string names;
    for (std::size_t i = 0; i < other.size() && i < 8; ++i) names += (i ? ", " : "") + other[i];
    if (other.size() > 8) names += ", ...";
    note("Nets of the drawing that are not the same as in the netlist of the file, " + std::to_string(other.size()) + " of " + std::to_string(listed.size()) + ": " + names);
}

// The pages of one design: further ones are sheets inside the first.
// `byName`: a plain name written on several pages is one net.
inline core::Schematic pagesTogether(std::vector<std::pair<std::string, core::Schematic>> pages, bool byName = true) {
    if (pages.empty()) return {};
    std::map<std::string, std::set<std::size_t>> on;
    for (std::size_t i = 0; i < pages.size(); ++i) for (const core::SchLabel& label : pages[i].second.labels) if (!label.hierarchical) on[label.net].insert(i);
    if (byName) for (auto& [name, page] : pages) for (core::SchLabel& label : page.labels) if (!label.hierarchical && on[label.net].size() > 1) label.global = true;
    core::Schematic top = std::move(pages[0].second);
    bool any = false;
    core::Coord right = 0, high = 0;
    const auto take = [&](core::Point p) { right = any ? std::max(right, p.x) : p.x, high = any ? std::max(high, p.y) : p.y, any = true; };
    for (const core::SchSymbol& symbol : top.symbols) for (const core::SymbolPin& pin : symbol.symbol.pins) take(core::pinPosition(symbol, pin));
    for (const core::SchWire& wire : top.wires) take(wire.a), take(wire.b);
    for (const core::SymbolGraphic& graphic : top.drawings) for (core::Point p : core::graphicCorners(graphic)) take(p);
    for (const core::SchText& text : top.texts) take(core::noteRoom(text).second);
    constexpr core::Coord grid = core::kSchematicGrid;
    std::set<std::string> names;
    for (const core::SchSheetBox& box : top.boxes) names.insert(box.name), take({box.position.x + box.width, box.position.y + box.height});
    for (std::size_t i = 1; i < pages.size(); ++i) {
        core::SchSheetBox box;
        box.name = pages[i].first.empty() ? "Page " + std::to_string(i + 1) : pages[i].first;
        for (int n = 2; !names.insert(box.name).second; ++n) box.name = (pages[i].first.empty() ? "Page" : pages[i].first) + " " + std::to_string(n);
        box.width = 10 * grid, box.height = 4 * grid;
        box.position = {(right / grid + 4) * grid, (high / grid - 6 * static_cast<core::Coord>(i)) * grid};
        const int index = top.addSheet(box);
        top.children[static_cast<std::size_t>(index)] = std::move(pages[i].second);
    }
    return top;
}

// The last steps of every import of a schematic: the papers, a look whether all of it can be, and the count.
inline void finishSchematic(core::Schematic& made, KicadProjectReport* report) {
    joinUnits(made);
    choosePapers(made);
    core::checkSchematic(made);
    if (!report) return;
    const std::function<void(const core::Schematic&)> count = [&](const core::Schematic& sheet) {
        ++report->sheets;
        report->symbols += static_cast<int>(sheet.symbols.size());
        report->wires += static_cast<int>(sheet.wires.size());
        report->labels += static_cast<int>(sheet.labels.size());
        for (const core::Schematic& child : sheet.children) count(child);
    };
    count(made);
}

}  // namespace ctrleda::io
