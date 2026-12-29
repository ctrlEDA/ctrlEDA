// What the board and the schematic of Easy-PC have in common: lines, names, what is said of a part, which pin is which pad.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "EasyPcFile.h"
#include "Pieces.h"
#include "ctrleda/core/Geometry.h"

namespace ctrleda::io::easypc {

using core::Coord;
using core::Point;

inline Coord nm(std::int64_t length) { return length * 100; }
inline Point pointOf(Place p) { return {nm(p.x), nm(p.y)}; }

inline std::vector<Piece> piecesOf(const Item* shape) {
    std::vector<Piece> made;
    if (!as(shape, What::Shape) && !as(shape, What::Track)) return made;
    std::vector<const Item*> corners;
    for (const Item* one : shape->items) if (as(one, What::Segment)) corners.push_back(one);
    for (std::size_t i = 0; i < corners.size() && (shape->closed || i + 1 < corners.size()); ++i) {
        const Item &from = *corners[i], &to = *corners[(i + 1) % corners.size()];
        Piece piece;
        piece.a = pointOf(from.at), piece.b = pointOf(to.at);
        if (from.angle != 0 && piece.a != piece.b) {
            piece.sweep = std::clamp(from.angle / 1000.0, -360.0, 360.0) * (from.left ? 1 : -1);
            const double t = std::tan(piece.sweep * 3.14159265358979323846 / 360), hx = static_cast<double>(piece.b.x - piece.a.x) / 2, hy = static_cast<double>(piece.b.y - piece.a.y) / 2;
            // One that is nearly straight has its middle too far away to count with.
            if (std::abs(t) < 1e-6 || std::hypot(hx, hy) / std::abs(t) > 1e12) piece.sweep = 0;
            else piece.centre = {piece.a.x + static_cast<Coord>(std::llround(hx - hy / t)), piece.a.y + static_cast<Coord>(std::llround(hy + hx / t))};
        }
        made.push_back(piece);
    }
    return made;
}
inline std::vector<Point> ringOf(const Item* shape) {
    std::vector<Point> ring = runOf(piecesOf(shape));
    while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
    return ring;
}
inline std::vector<std::vector<Point>> cutoutsOf(const Item* shape) {
    std::vector<std::vector<Point>> made;
    if (shape) for (const Item* one : shape->more) if (std::vector<Point> ring = ringOf(one); ring.size() >= 3) made.push_back(std::move(ring));
    return made;
}

// "__RESET__" has a line over it.
inline std::string withBars(const std::string& text) {
    std::string made;
    bool open = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '_' && i + 1 < text.size() && text[i + 1] == '_') made += open ? "}" : "~{", open = !open, ++i;
        else if (text[i] != '\r') made += text[i];
    }
    return open ? made + "}" : made;
}

inline const Item* netOf(const Item* node) { return as(node, What::Node) ? as(node->parent, What::Net) : nullptr; }

inline std::string small(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// What is said of a placed part: by its package, and by itself, which goes first.
struct Said {
    std::string value;                           // the field "Value", else the name of the component
    std::map<std::string, std::string> fields;
    std::string component, package, description;
    std::vector<std::pair<std::string, std::string>> shown;   // the fields that are to be seen beside it
};
inline Said saidOf(const Item& instance) {
    Said made;
    const Item* component = as(instance.symbol, What::Component);
    const Item *laid = component ? as(component->node, What::PcbComponent) : nullptr, *drawn = component ? as(component->node2, What::ScmComponent) : nullptr;
    if (drawn) made.component = withBars(drawn->name), made.description = drawn->text;
    if (laid) made.package = laid->name;
    std::map<std::string, const Item*> all;
    std::vector<std::string> order;
    for (const Item* list : {laid ? laid->attributes : nullptr, instance.attributes}) {
        for (const Item* one : those(list, What::Attribute)) {
            const Item* name = as(one->symbol, What::AttributeName);
            if (!name || name->name.empty()) continue;
            if (all.emplace(small(name->name), one).second) order.push_back(small(name->name));
            else all[small(name->name)] = one;
        }
    }
    for (const std::string& key : order) {
        const Item& one = *all[key];
        if (one.text.empty()) continue;
        if (one.shown) made.shown.push_back({key, one.text});
        if (key == "value") made.value = one.text;
        else made.fields[key == "manufacturer part number" || key == "mpn" ? "mpn" : one.symbol->name] = one.text;
    }
    if (made.value.empty()) made.value = made.component;
    else if (!made.component.empty()) made.fields.emplace("part", made.component);
    return made;
}

// A pin of a gate as the component has it.
struct Terminal {
    bool known = false, open = false;   // open: it is meant to stay without a net
    std::string number, shown;
};
inline Terminal terminalOf(const Item* laid, int gate, int terminal) {
    Terminal made;
    const Item* maps = as(laid, What::PcbComponent) ? laid->pads : nullptr;
    if (!maps || gate < 0 || gate >= static_cast<int>(maps->items.size()) || terminal < 0) return made;
    const Item* map = as(maps->items[static_cast<std::size_t>(gate)], What::GateMap);
    if (!map) return made;
    if (map->pads) {
        const Item* pin = terminal < static_cast<int>(map->pads->items.size()) ? as(map->pads->items[static_cast<std::size_t>(terminal)], What::GatePin) : nullptr;
        if (!pin) return made;
        made.known = true, made.open = (pin->flags & 1) != 0;
        std::string first;
        const std::vector<std::string> all = pinList(pin->name, &made.shown);
        const bool several = pin->text.find_first_of(",+=") != std::string::npos || (pin->text.find('-') != std::string::npos && pin->text.find('-') > 0);
        if (several && !all.empty()) for (const std::string& one : all) made.number += (made.number.empty() ? "" : ",") + one;
        else made.number = pin->name;
        if (made.shown.empty()) made.shown = pin->name;
    } else if (terminal < static_cast<int>(map->numbers.size()) && map->numbers[static_cast<std::size_t>(terminal)] != -1) {
        made.known = true, made.number = made.shown = std::to_string(map->numbers[static_cast<std::size_t>(terminal)]);
    }
    return made;
}

// The names of the pads of a footprint: a pad has the number of the pin that names it. One no pin names keeps its own
// number, or the first that is free when a pin has that.
inline std::map<int, std::string> padNames(const Item* laid, const std::vector<const Item*>& pads) {
    std::map<int, std::string> made;
    std::set<std::string> taken;
    const Item* maps = as(laid, What::PcbComponent) ? laid->pads : nullptr;
    for (const Item* map : those(maps, What::GateMap)) {
        for (const Item* pin : those(map->pads, What::GatePin)) {
            const std::vector<std::string> numbers = pinList(pin->name), on = pinList(pin->text);
            taken.insert(numbers.begin(), numbers.end());
            for (std::size_t i = 0; i < on.size(); ++i) {
                if (on[i].empty() || on[i].size() > 6 || !std::all_of(on[i].begin(), on[i].end(), [](unsigned char c) { return std::isdigit(c); })) continue;
                made.emplace(std::stoi(on[i]), on.size() == 1 ? pin->name : numbers.size() == on.size() ? numbers[i] : numbers.empty() ? on[i] : numbers.front());
            }
        }
        for (const int number : map->numbers) if (number != -1) made.emplace(number, std::to_string(number)), taken.insert(std::to_string(number));
    }
    for (const Item* pad : pads) {
        if (made.count(pad->number)) continue;
        std::string name = std::to_string(pad->number);
        if (pad->number == 0) { made[0] = ""; continue; }
        for (int i = 1; taken.count(name); ++i) name = std::to_string(i);
        made[pad->number] = name;
    }
    return made;
}

}  // namespace ctrleda::io::easypc
