#include "ctrleda/core/Directives.h"

#include <algorithm>
#include <functional>

#include "ctrleda/core/Geometry.h"

namespace ctrleda::core {

namespace {

std::vector<std::string> listed(const std::string& text) {
    std::vector<std::string> names;
    std::string name;
    const auto take = [&] {
        const std::size_t from = name.find_first_not_of(" \t"), to = name.find_last_not_of(" \t");
        if (from != std::string::npos) names.push_back(name.substr(from, to - from + 1));
        name.clear();
    };
    for (char c : text) c == ',' ? take() : name.push_back(c);
    take();
    return names;
}

bool onWire(Point p, const SchWire& wire) {
    return p.x >= std::min(wire.a.x, wire.b.x) && p.x <= std::max(wire.a.x, wire.b.x) && p.y >= std::min(wire.a.y, wire.b.y) && p.y <= std::max(wire.a.y, wire.b.y) &&
           (static_cast<double>(wire.b.x - wire.a.x) * static_cast<double>(p.y - wire.a.y) == static_cast<double>(wire.b.y - wire.a.y) * static_cast<double>(p.x - wire.a.x));
}

}  // namespace

std::vector<Point> areaCorners(const SymbolGraphic& drawing) {
    if (!drawing.area) return {};
    if (drawing.kind == SymbolGraphic::Kind::Polygon) return drawing.points;
    if (drawing.kind == SymbolGraphic::Kind::Rect) return {drawing.a, {drawing.b.x, drawing.a.y}, drawing.b, {drawing.a.x, drawing.b.y}};
    return {};
}

std::string areaText(const SymbolGraphic& drawing) {
    std::string text = drawing.netClass;
    const auto add = [&](const std::string& more) { text += (text.empty() ? "" : "  |  ") + more; };
    if (!drawing.partClass.empty()) add(drawing.partClass);
    if (drawing.notPlaced) add("DNP");
    return text;
}

Directives directivesOf(const Schematic& root) { return directivesOf(root, findSchematicNets(root)); }

Directives directivesOf(const Schematic& root, const SchConnectivity& known) {
    Directives says;
    std::map<std::string, std::vector<std::string>> given;
    const auto give = [&](const std::string& net, const std::string& netClass) {
        std::vector<std::string>& there = given[net];
        if (std::find(there.begin(), there.end(), netClass) == there.end()) there.push_back(netClass);
    };
    std::vector<int> path;
    const std::map<std::string, std::string> aliases = busAliases(root);
    struct Given { std::set<std::string> partClasses; bool notPlaced = false; };   // to all that is on a sheet, by the area its box is in
    const std::function<void(const Schematic&, const std::string&, const Given&)> walk = [&](const Schematic& sheet, const std::string& name, const Given& all) {
        std::vector<Given> below(sheet.boxes.size(), all);
        const bool written = std::any_of(sheet.texts.begin(), sheet.texts.end(), [](const SchText& text) { return text.directive; });
        const bool drawn = std::any_of(sheet.drawings.begin(), sheet.drawings.end(), [](const SymbolGraphic& drawing) { return drawing.area; });
        for (const SchSymbol& symbol : sheet.symbols) {
            if (symbol.symbol.power) continue;
            if (!all.partClasses.empty()) says.partClasses[symbol.reference].insert(all.partClasses.begin(), all.partClasses.end());
            if (all.notPlaced) says.notPlaced.insert(symbol.reference);
            const auto own = symbol.fields.find(kPartClassField);
            if (own != symbol.fields.end()) for (const std::string& one : listed(own->second)) says.partClasses[symbol.reference].insert(one);
        }
        const std::vector<SchNetOnSheet> nets = written || drawn ? netsOnSheet(root, path, known) : std::vector<SchNetOnSheet>{};
        // Whether a net has something of its own where `holds` says so: a pin, a name, a wire.
        const auto touches = [&](const SchNetOnSheet& net, const std::function<bool(Point)>& point, const std::function<bool(const SchWire&)>& wire) {
            for (int w : net.wires) if (wire(sheet.wires[static_cast<std::size_t>(w)])) return true;
            for (int l : net.labels) if (point(sheet.labels[static_cast<std::size_t>(l)].at)) return true;
            for (const auto& [s, p] : net.symbolPins) {
                const SchSymbol& symbol = sheet.symbols[static_cast<std::size_t>(s)];
                if (point(pinPosition(symbol, symbol.symbol.pins[static_cast<std::size_t>(p)]))) return true;
            }
            return false;
        };
        // A class given to a bus goes to all the nets in it.
        const auto giveBus = [&](const std::function<bool(const SchWire&)>& of, const std::string& classes) {
            std::vector<const SchWire*> buses, open;
            for (const SchWire& wire : sheet.wires) if (wire.bus) (of(wire) ? open : buses).push_back(&wire);
            const bool any = !open.empty();
            std::set<std::string> members;
            while (!open.empty()) {
                const SchWire& wire = *open.back();
                open.pop_back();
                for (const SchLabel& label : sheet.labels) {
                    if (!onWire(label.at, wire)) continue;
                    for (std::string& one : busMembers(writeOutBusAliases(label.net, aliases))) members.insert(std::move(one));
                }
                for (std::size_t i = 0; i < sheet.boxes.size(); ++i) {   // a bus that comes out of a sheet has the name of its pin
                    for (const SheetPin& pin : sheet.boxes[i].pins) {
                        if (onWire(pin.at, wire)) for (std::string& one : busMembers(writeOutBusAliases(pin.name, aliases))) members.insert(std::move(one));
                    }
                }
                std::erase_if(buses, [&](const SchWire* other) {
                    if (!onWire(other->a, wire) && !onWire(other->b, wire) && !onWire(wire.a, *other) && !onWire(wire.b, *other)) return false;
                    open.push_back(other);
                    return true;
                });
            }
            for (const SchNetOnSheet& net : nets) {
                if (std::none_of(net.labels.begin(), net.labels.end(), [&](int l) { return members.count(sheet.labels[static_cast<std::size_t>(l)].net) > 0; })) continue;
                for (const std::string& one : listed(classes)) give(net.name, one);
            }
            return any;
        };
        for (const SchText& text : sheet.texts) {
            if (!text.directive) continue;
            bool stands = giveBus([&](const SchWire& wire) { return onWire(text.at, wire); }, text.text);
            for (const SchNetOnSheet& net : nets) {
                if (!touches(net, [&](Point p) { return p == text.at; }, [&](const SchWire& wire) { return onWire(text.at, wire); })) continue;
                stands = true;
                for (const std::string& one : listed(text.text)) give(net.name, one);
            }
            if (!stands) says.problems.push_back({"directive_loose", "the net class " + text.text + " stands on no wire", text.at, name});
        }
        for (const SymbolGraphic& drawing : sheet.drawings) {
            const std::vector<Point> ring = areaCorners(drawing);
            if (ring.size() < 3) continue;
            std::vector<Shape> sides;
            for (std::size_t i = 0; i < ring.size(); ++i) sides.push_back(Shape::capsule(toVec(ring[i]), toVec(ring[(i + 1) % ring.size()]), 0));
            const auto inside = [&](Point p) { return insidePolygon(toVec(p), ring); };
            const auto crosses = [&](const SchWire& wire) {
                const Shape line = Shape::capsule(toVec(wire.a), toVec(wire.b), 0);
                return inside(wire.a) || inside(wire.b) || std::any_of(sides.begin(), sides.end(), [&](const Shape& side) { return distance(line, side) <= 0; });
            };
            if (!drawing.netClass.empty()) giveBus(crosses, drawing.netClass);
            for (const std::string& one : listed(drawing.netClass)) {
                for (const SchNetOnSheet& net : nets) if (touches(net, inside, crosses)) give(net.name, one);
            }
            for (const SchSymbol& symbol : sheet.symbols) {
                if (symbol.symbol.power || (!inside(symbol.position) && std::none_of(symbol.symbol.pins.begin(), symbol.symbol.pins.end(), [&](const SymbolPin& pin) { return inside(pinPosition(symbol, pin)); }))) continue;
                for (const std::string& one : listed(drawing.partClass)) says.partClasses[symbol.reference].insert(one);
                if (drawing.notPlaced) says.notPlaced.insert(symbol.reference);
            }
            for (std::size_t i = 0; i < sheet.boxes.size(); ++i) {
                const SchSheetBox& box = sheet.boxes[i];
                const Shape room = Shape::rect({static_cast<double>(box.position.x), static_cast<double>(box.position.y)}, {static_cast<double>(box.position.x + box.width), static_cast<double>(box.position.y + box.height)});
                if (!inside(box.position) && std::none_of(sides.begin(), sides.end(), [&](const Shape& side) { return distance(room, side) <= 0; })) continue;
                for (const std::string& one : listed(drawing.partClass)) below[i].partClasses.insert(one);
                below[i].notPlaced = below[i].notPlaced || drawing.notPlaced;
            }
        }
        for (std::size_t i = 0; i < std::min(sheet.children.size(), sheet.boxes.size()); ++i) {
            path.push_back(static_cast<int>(i));
            walk(sheet.children[i], name.empty() ? sheet.boxes[i].name : name + "/" + sheet.boxes[i].name, below[i]);
            path.pop_back();
        }
    };
    walk(root, {}, {});
    for (const auto& [net, classes] : given) for (const std::string& one : classes) says.netClasses[net] += (says.netClasses[net].empty() ? "" : ", ") + one;
    return says;
}

}  // namespace ctrleda::core
