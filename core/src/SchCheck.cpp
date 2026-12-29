#include "ctrleda/core/SchCheck.h"
#include "ctrleda/core/Directives.h"
#include "ctrleda/core/PinSwap.h"

#include "ctrleda/core/SchEdit.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <sstream>

namespace ctrleda::core {

namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// A name as it is compared with others: without the plus and the spaces around it, 5K5V as 5.5KV, in small letters.
std::string plainName(const std::string& given) {
    std::string text = given;
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(0, 1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    const auto digit = [&](std::size_t i) { return std::isdigit(static_cast<unsigned char>(text[i])) != 0; };
    std::size_t end = text.size();
    while (end > 0 && !digit(end - 1)) --end;
    if (end > 0) {
        const std::string unit = lower(text.substr(end));
        static const std::set<std::string> units{"", "f", "hz", "w", "v", "a", "h", "s", "m"};
        std::size_t start = end;
        std::size_t infix = std::string::npos;
        while (start > 0) {
            const char c = text[start - 1];
            if (digit(start - 1) || c == '.' || c == ',') { --start; continue; }
            if (infix == std::string::npos && (start > 1 || unit.empty()) && std::string("pnumLRFkKMGT").find(c) != std::string::npos && units.count(unit)) {
                infix = --start;
                continue;
            }
            break;
        }
        if (infix != std::string::npos) text = text.substr(0, infix) + "." + text.substr(infix + 1, end - infix - 1) + text[infix] + text.substr(end);
        if (start == 1 && text.front() == '+') text.erase(0, 1);
    }
    return lower(text);
}

bool onWire(Point p, const SchWire& wire) {
    return crossOf(wire.a, wire.b, p) == 0 && p.x >= std::min(wire.a.x, wire.b.x) && p.x <= std::max(wire.a.x, wire.b.x) && p.y >= std::min(wire.a.y, wire.b.y) && p.y <= std::max(wire.a.y, wire.b.y);
}

struct Sheet {
    const Schematic* drawing;
    std::string name;
    std::vector<int> path;
};

const char* pinWord(PinType type) {
    switch (type) {
        case PinType::Output: return "output";
        case PinType::PowerOut: return "supply output";
        case PinType::TriState: return "tri-state";
        case PinType::OpenCollector: return "open collector";
        case PinType::Bidirectional: return "bidirectional";
        case PinType::PowerIn: return "supply input";
        case PinType::Unspecified: return "unspecified";
        default: return pinTypeName(type);
    }
}

// Two pins on one net that KiCad's table of pin conflicts warns of or refuses, beyond two outputs and pins to be
// left open, which are findings of their own.
bool conflict(PinType a, PinType b) {
    const auto are = [&](PinType x, PinType y) { return (a == x && b == y) || (a == y && b == x); };
    return are(PinType::Output, PinType::TriState) || are(PinType::Output, PinType::OpenCollector) || are(PinType::PowerOut, PinType::TriState) ||
           are(PinType::PowerOut, PinType::OpenCollector) || are(PinType::PowerOut, PinType::Bidirectional) || are(PinType::PowerIn, PinType::TriState) ||
           are(PinType::TriState, PinType::OpenCollector);
}

bool drives(PinType type) { return type == PinType::Output || type == PinType::PowerOut; }

}  // namespace

const std::vector<PinType>& pinPairTypes() {
    static const std::vector<PinType> types = {PinType::Input, PinType::Output, PinType::Bidirectional, PinType::TriState, PinType::Passive, PinType::Unspecified, PinType::PowerIn, PinType::PowerOut, PinType::OpenCollector};
    return types;
}

Severity usualPinPairWeight(PinType a, PinType b) { return drives(a) && drives(b) ? Severity::Error : conflict(a, b) ? Severity::Warning : Severity::Ignore; }

static std::pair<std::string, std::string> pairOf(PinType a, PinType b) {
    const std::string x = pinTypeName(a), y = pinTypeName(b);
    return {std::min(x, y), std::max(x, y)};
}

Severity pinPairWeight(const std::map<std::pair<std::string, std::string>, Severity>& pairs, PinType a, PinType b) {
    const auto own = pairs.find(pairOf(a, b));
    return own == pairs.end() ? usualPinPairWeight(a, b) : own->second;
}

void setPinPairWeight(std::map<std::pair<std::string, std::string>, Severity>& pairs, PinType a, PinType b, Severity weight) {
    if (weight == usualPinPairWeight(a, b)) pairs.erase(pairOf(a, b));
    else pairs[pairOf(a, b)] = weight;
}

std::vector<SchProblem> furtherSchematicProblems(const Schematic& root, const SchLibrary& library, const std::map<std::pair<std::string, std::string>, Severity>& pairs) {
    std::vector<SchProblem> found;
    std::vector<Sheet> sheets;
    for (const std::vector<int>& path : sheetPaths(root)) {
        if (const Schematic* drawing = root.sheetAt(path)) sheets.push_back({drawing, sheetPathName(root, path), path});
    }
    const SchConnectivity nets = findSchematicNets(root);
    const std::map<std::string, std::string> aliases = busAliases(root);
    const auto isBus = [&](const std::string& name) { return aliases.count(name) || !busMembers(writeOutBusAliases(name, aliases)).empty(); };
    const auto members = [&](const std::string& name) { return busMembers(writeOutBusAliases(name, aliases)); };

    // Where each part is, unit by unit, over all sheets.
    struct Placed { const SchSymbol* symbol; const Sheet* sheet; };
    std::map<std::string, std::vector<Placed>> parts;
    std::map<std::string, std::pair<std::string, std::string>> everywhere;   // lower-case global names and supplies -> as written, what it is
    std::set<std::pair<std::string, std::string>> alike;
    const auto similar = [&](std::map<std::string, std::pair<std::string, std::string>>& known, const std::string& name, const char* what, Point at, const std::string& sheet) {
        const auto [place, added] = known.try_emplace(plainName(name), name, what);
        if (added || place->second.first == name || !alike.insert({place->second.first, name}).second) return;
        found.push_back({"similar_names", "the " + std::string(what) + " " + name + " and the " + place->second.second + " " + place->second.first +
                             (lower(name) == lower(place->second.first) ? " differ only in capital letters" : " are written almost the same"), at, sheet});
    };
    for (const Sheet& sheet : sheets) {
        for (const SchSymbol& symbol : sheet.drawing->symbols) {
            if (symbol.symbol.power) {
                if (!symbol.value.empty()) similar(everywhere, symbol.value, "supply", symbol.position, sheet.name);
                continue;
            }
            parts[symbol.reference].push_back({&symbol, &sheet});
        }
        for (const SchLabel& label : sheet.drawing->labels) {
            if (label.global) similar(everywhere, label.net, "net name", label.at, sheet.name);
        }
    }

    for (const Sheet& sheet : sheets) {
        const Schematic& drawing = *sheet.drawing;
        std::map<std::string, std::pair<std::string, std::string>> here = everywhere;
        for (const SchLabel& label : drawing.labels) {
            if (!label.global) similar(here, label.net, "net name", label.at, sheet.name);
        }
        // A mark for an open pin that is on no pin.
        for (Point at : drawing.noConnects) {
            bool held = std::any_of(drawing.labels.begin(), drawing.labels.end(), [&](const SchLabel& label) { return label.at == at; }) ||
                        std::any_of(drawing.boxes.begin(), drawing.boxes.end(), [&](const SchSheetBox& box) { return std::any_of(box.pins.begin(), box.pins.end(), [&](const SheetPin& pin) { return pin.at == at; }); }) ||
                        std::any_of(drawing.wires.begin(), drawing.wires.end(), [&](const SchWire& wire) { return wire.a == at || wire.b == at; });
            for (std::size_t s = 0; s < drawing.symbols.size() && !held; ++s) {
                held = std::any_of(drawing.symbols[s].symbol.pins.begin(), drawing.symbols[s].symbol.pins.end(), [&](const SymbolPin& pin) { return pinPosition(drawing.symbols[s], pin) == at; });
            }
            if (!held) found.push_back({"no_connect_open", "a mark for an open pin is on no pin", at, sheet.name});
        }
        // Sheets inside with one name.
        std::set<std::string> boxes;
        for (const SchSheetBox& box : drawing.boxes) {
            if (!boxes.insert(lower(box.name)).second) found.push_back({"duplicate_sheet", "two sheets are called " + box.name, box.position, sheet.name});
        }
        // A bus and a plain wire mixed up: a name of a bus on a wire, a bus on the pin of a part.
        for (const SchLabel& label : drawing.labels) {
            if (!isBus(label.net) || aliases.count(label.net)) continue;
            const bool bus = std::any_of(drawing.wires.begin(), drawing.wires.end(), [&](const SchWire& wire) { return wire.bus && onWire(label.at, wire); });
            const bool wire = std::any_of(drawing.wires.begin(), drawing.wires.end(), [&](const SchWire& w) { return !w.bus && onWire(label.at, w); });
            if (wire && !bus) found.push_back({"bus_net_mixed", "the name of a bus " + label.net + " is on a wire of one net", label.at, sheet.name});
        }
        for (const SchWire& wire : drawing.wires) {
            if (!wire.bus) continue;
            for (const SchSymbol& symbol : drawing.symbols) {
                for (const SymbolPin& pin : symbol.symbol.pins) {
                    const Point at = pinPosition(symbol, pin);
                    if (wire.a == at || wire.b == at) found.push_back({"bus_net_mixed", "a bus ends on the pin " + symbol.reference + "." + pin.number, at, sheet.name});
                }
            }
        }
        // Two names on one bus that share no net.
        std::vector<int> line(drawing.wires.size());
        for (std::size_t i = 0; i < line.size(); ++i) line[i] = static_cast<int>(i);
        const std::function<int(int)> top = [&](int i) { return line[static_cast<std::size_t>(i)] == i ? i : top(line[static_cast<std::size_t>(i)]); };
        for (std::size_t i = 0; i < drawing.wires.size(); ++i) {
            for (std::size_t j = i + 1; j < drawing.wires.size() && drawing.wires[i].bus; ++j) {
                const SchWire &a = drawing.wires[i], &b = drawing.wires[j];
                if (b.bus && (onWire(a.a, b) || onWire(a.b, b) || onWire(b.a, a) || onWire(b.b, a))) line[static_cast<std::size_t>(top(static_cast<int>(i)))] = top(static_cast<int>(j));
            }
        }
        std::map<int, std::vector<const SchLabel*>> onBus;
        for (const SchLabel& label : drawing.labels) {
            for (std::size_t i = 0; i < drawing.wires.size(); ++i) {
                if (drawing.wires[i].bus && onWire(label.at, drawing.wires[i]) && isBus(label.net)) {
                    onBus[top(static_cast<int>(i))].push_back(&label);
                    break;
                }
            }
        }
        for (const auto& [bus, labels] : onBus) {
            for (std::size_t i = 1; i < labels.size(); ++i) {
                const std::vector<std::string> first = members(labels[0]->net), second = members(labels[i]->net);
                if (std::none_of(second.begin(), second.end(), [&](const std::string& n) { return std::find(first.begin(), first.end(), n) != first.end(); })) {
                    found.push_back({"bus_no_shared", "the buses " + labels[0]->net + " and " + labels[i]->net + " are one line but share no net", labels[i]->at, sheet.name});
                }
            }
        }
        // Where four ways meet: easy to take for a crossing.
        std::map<std::pair<Coord, Coord>, int> ways;
        for (const SchWire& wire : drawing.wires) {
            ++ways[{wire.a.x, wire.a.y}], ++ways[{wire.b.x, wire.b.y}];
        }
        for (const SchSymbol& symbol : drawing.symbols) {
            std::set<std::pair<Coord, Coord>> own;   // pins of one part on one spot are one way
            for (const SymbolPin& pin : symbol.symbol.pins) {
                const Point at = pinPosition(symbol, pin);
                if (own.insert({at.x, at.y}).second) ++ways[{at.x, at.y}];
            }
        }
        for (auto& [at, count] : ways) {
            for (const SchWire& wire : drawing.wires) {
                const Point p{at.first, at.second};
                if (onWire(p, wire) && !(wire.a == p) && !(wire.b == p)) count += 2;
            }
            if (count >= 4) found.push_back({"four_way", "four wires or pins are joined at one point", {at.first, at.second}, sheet.name});
        }
        for (const SchText& text : drawing.texts) {
            const std::string filled = frameText(text.text, drawing.sheet, "x");
            const std::size_t open = filled.find("${");
            if (open != std::string::npos && filled.find('}', open) != std::string::npos) found.push_back({"text_variable", "a note has a variable nothing gives a value: " + filled.substr(open, filled.find('}', open) - open + 1), text.at, sheet.name});
        }
        for (const auto& [name, words] : drawing.busAliases) {
            const auto first = aliases.find(name);
            if (first != aliases.end() && first->second != words) found.push_back({"alias_conflict", "the bus alias " + name + " stands for other nets on another sheet", {}, sheet.name});
        }
        // Names that lead to one pin only.
        for (const SchNetOnSheet& net : netsOnSheet(root, sheet.path, nets)) {
            if (net.labels.empty() || net.pins.size() != 1 || net.leftOpen || net.supplySymbols > 0) continue;
            const SchLabel& label = drawing.labels[static_cast<std::size_t>(net.labels.front())];
            found.push_back({"label_one_pin", "the net name " + label.net + " leads to one pin only: " + net.pins[0].first + "." + net.pins[0].second, label.at, sheet.name});
        }
    }

    // One pin of a part on two nets: units that share a supply pin wired apart, or a pin drawn twice.
    std::map<std::pair<std::string, std::string>, std::string> netOfPin;
    std::map<std::pair<std::string, std::string>, PinType> typeOf;
    for (const auto& [reference, places] : parts) {
        for (const Placed& placed : places) for (const SymbolPin& pin : placed.symbol->symbol.pins) typeOf.emplace(std::pair{reference, pin.number}, pin.type);
    }
    const auto placeOf = [&](const std::string& reference) -> std::pair<Point, std::string> {
        const auto part = parts.find(reference);
        return part == parts.end() ? std::pair<Point, std::string>{} : std::pair{part->second[0].symbol->position, part->second[0].sheet->name};
    };
    for (const SchNet& net : nets.nets) {
        for (const auto& pin : net.pins) {
            const auto [known, added] = netOfPin.try_emplace(pin, net.name);
            // Two parts of one reference are another mistake: their pins are not one.
            const auto part = parts.find(pin.first);
            const bool one = part != parts.end() && (part->second.size() == 1 || part->second[0].symbol->symbol.units > 1);
            if (!added && known->second != net.name && one) {
                const auto [at, sheet] = placeOf(pin.first);
                found.push_back({"pin_two_nets", "the pin " + pin.first + "." + pin.second + " is on two nets: " + known->second + " and " + net.name, at, sheet});
            }
        }
        // Pins that do not go together, one finding for a net.
        bool told = false, vague = false;
        for (std::size_t i = 0; i < net.pins.size() && !told; ++i) {
            for (std::size_t j = i + 1; j < net.pins.size() && !told; ++j) {
                const PinType a = typeOf[net.pins[i]], b = typeOf[net.pins[j]];
                const Severity weight = pinPairWeight(pairs, a, b);
                if (weight == Severity::Ignore || a == PinType::NoConnect || b == PinType::NoConnect) continue;
                // Two outputs are a finding of their own, unless the rules say something else of them.
                const bool own = pairs.count(pairOf(a, b)) > 0;
                if (!own && drives(a) && drives(b)) continue;
                const auto [at, sheet] = placeOf(net.pins[i].first);
                found.push_back({"pin_conflict", std::string(pinWord(a)) + " " + net.pins[i].first + "." + net.pins[i].second + " and " + pinWord(b) + " " + net.pins[j].first + "." + net.pins[j].second + " are joined on " + net.name, at, sheet, own ? static_cast<int>(weight) : -1});
                told = true;
            }
        }
        for (std::size_t i = 0; i < net.pins.size() && !vague && net.pins.size() > 1; ++i) {
            if (typeOf[net.pins[i]] != PinType::Unspecified) continue;
            const auto [at, sheet] = placeOf(net.pins[i].first);
            found.push_back({"pin_unspecified", "the pin " + net.pins[i].first + "." + net.pins[i].second + " on " + net.name + " does not say what it does", at, sheet});
            vague = true;
        }
    }

    for (const auto& [reference, places] : parts) {
        const SchSymbol& first = *places[0].symbol;
        const std::string& sheet = places[0].sheet->name;
        if (reference.empty() || reference.back() == '?' || std::none_of(reference.begin(), reference.end(), [](unsigned char c) { return std::isdigit(c); })) {
            for (const Placed& placed : places) found.push_back({"not_annotated", "the part " + (reference.empty() ? first.symbol.name : reference) + " has no number", placed.symbol->position, placed.sheet->name});
            continue;
        }
        for (std::size_t i = 1; i < places.size(); ++i) {
            const SchSymbol& other = *places[i].symbol;
            if (first.symbol.units < 2 || other.symbol.name != first.symbol.name) continue;
            if (other.value != first.value) found.push_back({"unit_values", "units of " + reference + " have different values: " + first.value + " and " + other.value, other.position, places[i].sheet->name});
            if (other.footprint != first.footprint) found.push_back({"unit_footprints", "units of " + reference + " have different footprints: " + first.footprint + " and " + other.footprint, other.position, places[i].sheet->name});
        }
        for (const Placed& placed : places) {
            for (const auto& [field, text] : placed.symbol->fields) {
                if (!field.empty() && (std::isspace(static_cast<unsigned char>(field.front())) || std::isspace(static_cast<unsigned char>(field.back())))) {
                    found.push_back({"field_spaces", "the field \"" + field + "\" of " + reference + " begins or ends with a space", placed.symbol->position, placed.sheet->name});
                }
            }
            if (placed.symbol->unit > std::max(1, placed.symbol->symbol.units)) found.push_back({"unit_unknown", reference + " has a unit " + std::to_string(placed.symbol->unit) + " its symbol does not have", placed.symbol->position, placed.sheet->name});
        }
        // A supply pin called GND that is not on the ground, though another supply pin of the part is.
        std::string ground;
        const auto grounded = [](const std::string& name) {
            const std::string word = lower(name.substr(name.rfind('/') == std::string::npos ? 0 : name.rfind('/') + 1));
            return word.find("gnd") != std::string::npos || word == "earth" || word.rfind("earth_", 0) == 0 || word == "vss" || word == "vssa";
        };
        const auto supplyPin = [](const SymbolPin& pin) { return pin.type == PinType::PowerIn || pin.type == PinType::PowerOut; };
        for (const Placed& placed : places) {
            for (const SymbolPin& pin : placed.symbol->symbol.pins) {
                const auto on = netOfPin.find({reference, pin.number});
                if (supplyPin(pin) && on != netOfPin.end() && grounded(on->second)) ground = on->second;
            }
        }
        for (const Placed& placed : places) {
            for (const SymbolPin& pin : placed.symbol->symbol.pins) {
                const auto on = netOfPin.find({reference, pin.number});
                if (!ground.empty() && supplyPin(pin) && grounded(pin.name) && on != netOfPin.end() && !grounded(on->second)) {
                    found.push_back({"ground_pin", "the pin " + reference + "." + pin.number + " (" + pin.name + ") is on " + on->second + ", others of the part are on " + ground, pinPosition(*placed.symbol, pin), placed.sheet->name});
                }
            }
        }

        // Against the libraries.
        const SymbolDef* def = nullptr;
        if (library.symbols) {
            const auto known = library.symbols->find(first.symbol.name);
            if (known != library.symbols->end()) def = &known->second;
            else found.push_back({"symbol_missing", "the symbol " + first.symbol.name + " of " + reference + " is in no library", first.position, sheet});
        }
        if (first.symbol.units > 1) {
            std::set<int> there;
            for (const Placed& placed : places) there.insert(placed.symbol->unit);
            std::string missing;
            bool power = false, input = false;
            for (int unit = 1; unit <= first.symbol.units; ++unit) {
                if (there.count(unit)) continue;
                missing += (missing.empty() ? "" : ", ") + std::to_string(unit);
                for (const SymbolPin& pin : def ? def->pins : std::vector<SymbolPin>{}) {
                    if (pin.unit != unit) continue;
                    power = power || pin.type == PinType::PowerIn;
                    input = input || pin.type == PinType::Input || pin.type == PinType::Bidirectional;
                }
            }
            if (power) found.push_back({"unit_missing_power", "units of " + reference + " with supply pins are not placed: " + missing, first.position, sheet});
            else if (!missing.empty()) found.push_back({"unit_missing", "units of " + reference + " are not placed" + (input ? " and their inputs stay open" : "") + ": " + missing, first.position, sheet});
        }
        for (const Placed& placed : places) {
            if (!def || def->units != placed.symbol->symbol.units) {
                if (def) found.push_back({"symbol_changed", "the symbol of " + reference + " differs from " + def->name + " in the library", placed.symbol->position, placed.sheet->name});
                continue;
            }
            const SymbolDef own = def->units > 1 ? symbolUnit(*def, placed.symbol->unit) : *def;
            bool same = own.pins.size() == placed.symbol->symbol.pins.size();
            for (std::size_t p = 0; p < own.pins.size() && same; ++p) {
                const SymbolPin &a = own.pins[p], &b = placed.symbol->symbol.pins[p];
                same = a.number == b.number && a.name == b.name && a.at == b.at && a.type == b.type;
            }
            if (!same) found.push_back({"symbol_changed", "the symbol of " + reference + " differs from " + def->name + " in the library", placed.symbol->position, placed.sheet->name});
        }
        if (library.footprints && !first.footprint.empty()) {
            const auto footprint = library.footprints->find(first.footprint);
            if (footprint == library.footprints->end()) {
                found.push_back({"footprint_missing", "the footprint " + first.footprint + " of " + reference + " is in no library", first.position, sheet});
            } else {
                std::set<std::string> pads;
                for (const Pad& pad : footprint->second.pads) pads.insert(pad.name);
                std::string without;
                for (const Placed& placed : places) {
                    for (const SymbolPin& pin : placed.symbol->symbol.pins) {
                        for (const std::string& number : padsOfPin(*placed.symbol, pin.number)) {
                            if (!pads.count(number) && pin.type != PinType::NoConnect) without += (without.empty() ? "" : ", ") + number;
                        }
                    }
                }
                if (!without.empty()) found.push_back({"pin_without_pad", "pins of " + reference + " have no pad in " + first.footprint + ": " + without, first.position, sheet});
            }
            // "R_* C_*": what the maker of the symbol meant it for.
            const auto filters = first.fields.find("ki_fp_filters");
            if (filters != first.fields.end() && !filters->second.empty()) {
                bool fits = false;
                std::string word;
                const std::string bare = first.footprint.substr(first.footprint.rfind(':') == std::string::npos ? 0 : first.footprint.rfind(':') + 1);
                for (char c : filters->second + " ") {
                    if (c != ' ') { word += c; continue; }
                    fits = fits || (!word.empty() && matchesPattern(word.find(':') == std::string::npos ? bare : first.footprint, word));
                    word.clear();
                }
                if (!fits) found.push_back({"footprint_filter", "the footprint " + first.footprint + " of " + reference + " is not one its symbol is meant for: " + filters->second, first.position, sheet});
            }
        }
        for (const Placed& placed : places) {
            for (const SymbolPin& pin : placed.symbol->symbol.pins) {
                if (!pin.number.empty() && (pin.number.front() == '[' || pin.number.back() == ']') && expandPinNumber(pin.number).size() == 1) {
                    found.push_back({"stacked_pin", "the number " + pin.number + " of a pin of " + reference + " looks like several pins but cannot be read so", pinPosition(*placed.symbol, pin), placed.sheet->name});
                }
            }
        }
    }
    return found;
}

const std::vector<SchCheckType>& schematicCheckTypes() {
    static const std::vector<SchCheckType> types = {
        {"unconnected_pin", "A pin is not connected", Severity::Error},
        {"input_not_driven", "Nothing drives an input", Severity::Error},
        {"power_not_driven", "Nothing supplies a supply pin", Severity::Error},
        {"output_conflict", "Two outputs drive one net", Severity::Error},
        {"pin_conflict", "Pins are joined that do not go together", Severity::Warning},
        {"pin_unspecified", "A wired pin does not say what it does", Severity::Ignore},
        {"no_connect_connected", "A pin or a net to be left open is wired", Severity::Warning},
        {"no_connect_open", "A mark for an open pin is on no pin", Severity::Warning},
        {"pin_two_nets", "One pin of a part is on two nets", Severity::Error},
        {"ground_pin", "A ground pin is not on the ground its part has", Severity::Warning},
        {"dangling_wire", "A wire ends on nothing", Severity::Warning},
        {"four_way", "Four wires or pins are joined at one point", Severity::Ignore},
        {"off_grid", "A pin or the end of a wire is off the grid", Severity::Warning},
        {"loose_label", "A net name leads to no pin", Severity::Error},
        {"label_one_pin", "A net name leads to one pin only", Severity::Warning},
        {"label_multiple_wires", "A net name lies where wires cross", Severity::Warning},
        {"global_label_single", "A global net name is placed only once", Severity::Ignore},
        {"label_local_global", "A plain net name is spelled as a global one", Severity::Warning},
        {"similar_names", "Two net names are written almost the same", Severity::Warning},
        {"two_names", "One net has several names", Severity::Warning},
        {"duplicate_reference", "Two parts have one reference", Severity::Error},
        {"not_annotated", "A part has no number", Severity::Error},
        {"no_footprint", "A part has no footprint", Severity::Warning},
        {"unit_values", "Units of one part have different values", Severity::Error},
        {"unit_footprints", "Units of one part have different footprints", Severity::Error},
        {"unit_missing", "A unit of a part is not placed", Severity::Warning},
        {"unit_missing_power", "A unit with supply pins is not placed", Severity::Error},
        {"unit_unknown", "A part has a unit its symbol does not have", Severity::Error},
        {"sheet_pin_open", "A pin of a sheet box is not connected", Severity::Error},
        {"sheet_pin_unused", "A pin of a sheet box has no net name inside", Severity::Error},
        {"hierarchical_label_unconnected", "A hierarchical net name has no pin on its sheet box", Severity::Error},
        {"duplicate_sheet", "Two sheets have one name", Severity::Error},
        {"outside_frame", "Something is outside the frame of the sheet", Severity::Warning},
        {"bus_member", "A wire enters a bus without the name of one of its nets", Severity::Warning},
        {"bus_net_mixed", "A bus and a wire of one net are mixed up", Severity::Error},
        {"bus_no_shared", "Two names of one bus share no net", Severity::Error},
        {"alias_conflict", "A bus alias means something else on another sheet", Severity::Error},
        {"field_spaces", "The name of a field begins or ends with a space", Severity::Warning},
        {"class_unknown", "The schematic names a net class the board does not have", Severity::Error},
        {"directive_loose", "A net class written on the sheet stands on no wire", Severity::Warning},
        {"text_variable", "A note has a variable nothing gives a value", Severity::Error},
        {"stacked_pin", "The number of a pin cannot be read", Severity::Warning},
        {"symbol_changed", "A symbol differs from the one in the library", Severity::Ignore},
        {"symbol_missing", "A symbol is in no library", Severity::Ignore},
        {"footprint_missing", "A footprint is in no library", Severity::Ignore},
        {"footprint_filter", "A footprint is not one the symbol is meant for", Severity::Warning},
        {"pin_without_pad", "A pin has no pad in the footprint", Severity::Error},
    };
    return types;
}

Severity schematicSeverityOf(const Rules& rules, const std::string& type) {
    const auto set = rules.severity.find(type);
    if (set != rules.severity.end()) return set->second;
    for (const SchCheckType& known : schematicCheckTypes()) {
        if (type == known.type) return known.severity;
    }
    return Severity::Error;
}

std::vector<SchProblem> checkSchematicOf(const Board& board, const SchLibrary& library, std::vector<SchProblem> more) {
    std::vector<SchProblem> all = findSchematicNets(board.schematic).problems, kept;
    const auto append = [&](std::vector<SchProblem> next) { all.insert(all.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end())); };
    append(offGridPins(board.schematic));
    {
        const Directives says = directivesOf(board.schematic);
        append(says.problems);
        std::set<std::string> told;
        for (const auto& [net, classes] : says.netClasses) {
            std::istringstream list(classes);
            for (std::string netClass; std::getline(list, netClass, ',');) {
                netClass.erase(0, netClass.find_first_not_of(' '));
                if (std::any_of(board.rules.classes.begin(), board.rules.classes.end(), [&](const NetClass& one) { return one.name == netClass; }) || !told.insert(netClass).second) continue;
                all.push_back({"class_unknown", "the net " + net + " is of the class " + netClass + ", which the board does not have", {}, {}});
            }
        }
    }
    // Outputs together, where the rules say something else of them: those the rules leave as they are stay findings.
    if (std::any_of(board.rules.pinPairs.begin(), board.rules.pinPairs.end(), [](const auto& pair) { return drives(pinTypeFromName(pair.first.first)) && drives(pinTypeFromName(pair.first.second)); })) {
        std::map<std::pair<std::string, std::string>, PinType> types;
        for (const SchSymbol& symbol : flattenSchematic(board.schematic).symbols) for (const SymbolPin& pin : symbol.symbol.pins) types[{symbol.reference, pin.number}] = pin.type;
        std::set<std::string> kept;   // the nets with two outputs that still are an error
        for (const SchNet& net : findSchematicNets(board.schematic).nets) {
            std::map<PinType, int> count;
            for (const auto& pin : net.pins) if (drives(types[pin])) ++count[types[pin]];
            for (const auto& [a, n] : count) for (const auto& [b, m] : count) {
                if ((a != b || n > 1) && !board.rules.pinPairs.count(pairOf(a, b))) kept.insert(net.name);
            }
        }
        std::erase_if(all, [&](const SchProblem& problem) {
            if (problem.type != "output_conflict") return false;
            const std::size_t on = problem.message.rfind(" on ");
            return on == std::string::npos || !kept.count(problem.message.substr(on + 4));
        });
    }
    append(furtherSchematicProblems(board.schematic, library, board.rules.pinPairs));
    append(std::move(more));
    for (SchProblem& problem : all) {
        Severity severity = schematicSeverityOf(board.rules, problem.type);
        if (severity == Severity::Ignore) continue;
        if (problem.weight >= 0) severity = static_cast<Severity>(problem.weight);
        const bool lookedAt = std::any_of(board.rules.excluded.begin(), board.rules.excluded.end(), [&](const Rules::Excluded& excluded) {
            return excluded.type == problem.type && excluded.at == problem.at && excluded.sheet == problem.sheet;
        });
        if (lookedAt) continue;
        problem.warning = severity == Severity::Warning;
        kept.push_back(std::move(problem));
    }
    // What is wrong before what is only odd.
    std::stable_sort(kept.begin(), kept.end(), [](const SchProblem& a, const SchProblem& b) { return a.warning < b.warning; });
    return kept;
}

}  // namespace ctrleda::core
