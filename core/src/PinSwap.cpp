#include "ctrleda/core/PinSwap.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

namespace ctrleda::core {

namespace {

// Every placed symbol of the drawing that is a unit of the part.
void collect(Schematic& sheet, const std::string& reference, std::vector<SchSymbol*>& found) {
    for (SchSymbol& symbol : sheet.symbols) if (symbol.reference == reference) found.push_back(&symbol);
    for (Schematic& child : sheet.children) collect(child, reference, found);
}

// The references of the same part on the other uses of its sheet.
std::set<std::string> twins(const Schematic& root, const std::string& reference) {
    std::set<std::string> all{reference};
    // The boxes with the same `drawing`, on whatever sheets.
    std::map<std::string, std::vector<const Schematic*>> shared;
    const std::function<void(const Schematic&)> gather = [&](const Schematic& sheet) {
        for (std::size_t i = 0; i < std::min(sheet.boxes.size(), sheet.children.size()); ++i) {
            if (!sheet.boxes[i].drawing.empty()) shared[sheet.boxes[i].drawing].push_back(&sheet.children[i]);
            gather(sheet.children[i]);
        }
    };
    gather(root);
    const std::function<void(const Schematic&)> look = [&](const Schematic& sheet) {
        for (std::size_t i = 0; i < std::min(sheet.boxes.size(), sheet.children.size()); ++i) {
            // The boxes of one drawing: those that repeat it and the first one.
            std::vector<const Schematic*> uses;
            const std::string head = sheet.boxes[i].copyOf.empty() ? sheet.boxes[i].name : sheet.boxes[i].copyOf;
            for (std::size_t k = 0; k < std::min(sheet.boxes.size(), sheet.children.size()); ++k) {
                if (sheet.boxes[k].name == head || sheet.boxes[k].copyOf == head) uses.push_back(&sheet.children[k]);
            }
            if (!sheet.boxes[i].drawing.empty()) uses = shared[sheet.boxes[i].drawing];
            if (uses.size() > 1) {
                const std::function<void(std::vector<const Schematic*>)> beside = [&](std::vector<const Schematic*> same) {
                    std::set<int> ids;
                    for (const Schematic* one : same) for (const SchSymbol& symbol : one->symbols) if (symbol.id > 0 && all.count(symbol.reference)) ids.insert(symbol.id);
                    for (const Schematic* one : same) for (const SchSymbol& symbol : one->symbols) if (ids.count(symbol.id)) all.insert(symbol.reference);
                    for (std::size_t c = 0; c < same[0]->children.size(); ++c) {
                        std::vector<const Schematic*> below;
                        for (const Schematic* one : same) if (c < one->children.size()) below.push_back(&one->children[c]);
                        beside(below);
                    }
                };
                beside(uses);
            }
            look(sheet.children[i]);
        }
    };
    look(root);
    return all;
}

void swapPadNets(Board& board, const std::set<std::string>& references, const std::vector<std::pair<std::string, std::string>>& pads) {
    for (Footprint& footprint : board.footprints) {
        if (!references.count(footprint.reference)) continue;
        std::map<std::string, int> was;
        for (const Pad& pad : footprint.pads) was.emplace(pad.name, pad.net);
        for (Pad& pad : footprint.pads) {
            for (const auto& [a, b] : pads) {
                if (pad.name == a && was.count(b)) pad.net = was[b];
                else if (pad.name == b && was.count(a)) pad.net = was[a];
            }
        }
    }
}

std::vector<std::pair<std::string, std::string>> padPairs(const SchSymbol& symbol, const std::string& a, const std::string& b) {
    const std::vector<std::string> first = padsOfPin(symbol, a), second = padsOfPin(symbol, b);
    if (first.size() != second.size()) throw std::invalid_argument("pins " + a + " and " + b + " do not go to the same number of pads");
    std::vector<std::pair<std::string, std::string>> pairs;
    for (std::size_t i = 0; i < first.size(); ++i) pairs.emplace_back(first[i], second[i]);
    return pairs;
}

}  // namespace

std::map<std::string, std::string> readPinMap(const std::string& text) {
    std::map<std::string, std::string> map;
    std::size_t at = 0;
    const auto gap = [](char c) { return c == ' ' || c == ';' || c == '\n' || c == '\t'; };
    while (at < text.size()) {
        while (at < text.size() && gap(text[at])) ++at;
        std::size_t end = at;
        int depth = 0;
        while (end < text.size() && (depth > 0 || !gap(text[end]))) {
            if (text[end] == '[') ++depth;
            if (text[end] == ']') --depth;
            ++end;
        }
        const std::string word = text.substr(at, end - at);
        const std::size_t equals = word.rfind('=');
        if (equals != std::string::npos && equals > 0 && equals + 1 < word.size()) map[word.substr(0, equals)] = word.substr(equals + 1);
        at = end + 1;
    }
    return map;
}

std::string writePinMap(const std::map<std::string, std::string>& map) {
    std::string text;
    for (const auto& [pin, pads] : map) {
        if (pin == pads || pads.empty()) continue;
        text += (text.empty() ? "" : " ") + pin + "=" + (pads.find(',') != std::string::npos && pads.front() != '[' ? "[" + pads + "]" : pads);
    }
    return text;
}

std::vector<std::string> padsOfPin(const SchSymbol& symbol, const std::string& number) {
    const auto field = symbol.fields.find(kPinMapField);
    if (field != symbol.fields.end() && !field->second.empty()) {
        const std::map<std::string, std::string> map = readPinMap(field->second);
        if (const auto found = map.find(number); found != map.end()) return found->second == "-" ? std::vector<std::string>{} : expandPinNumber(found->second);
    }
    return expandPinNumber(number);
}

std::vector<SwapPin> swapPins(const Schematic& schematic, const std::string& reference) {
    std::vector<SwapPin> pins;
    std::map<std::string, std::string> nets;
    for (const SchNet& net : findSchematicNets(schematic).nets) {
        for (const auto& [part, pin] : net.pins) if (part == reference) nets[pin] = net.name;
    }
    std::set<std::string> seen;
    for (const SchSymbol& symbol : flattenSchematic(schematic).symbols) {
        if (symbol.reference != reference) continue;
        for (const SymbolPin& pin : symbol.symbol.pins) {
            if (!seen.insert(pin.number).second) continue;
            pins.push_back({pin.number, pin.name, nets.count(pin.number) ? nets[pin.number] : std::string{}, pin.unit == 0 ? 0 : symbol.unit, pin.type});
        }
    }
    std::sort(pins.begin(), pins.end(), [](const SwapPin& a, const SwapPin& b) {
        const auto key = [](const std::string& n) { return std::pair{n.size(), n}; };
        return key(a.number) < key(b.number);
    });
    return pins;
}

namespace {

// Pairs of pin numbers that stand in the same place of two units; empty when the units are not alike.
std::vector<std::pair<std::string, std::string>> unitPairs(const SchSymbol& a, const SchSymbol& b) {
    std::vector<std::pair<std::string, std::string>> pairs;
    std::vector<const SymbolPin*> first, second;
    for (const SymbolPin& pin : a.symbol.pins) if (pin.unit != 0) first.push_back(&pin);
    for (const SymbolPin& pin : b.symbol.pins) if (pin.unit != 0) second.push_back(&pin);
    if (first.empty() || first.size() != second.size()) return {};
    std::vector<char> used(second.size());
    for (const SymbolPin* pin : first) {
        bool found = false;
        for (std::size_t i = 0; i < second.size() && !found; ++i) {
            if (used[i] || !(second[i]->at == pin->at) || second[i]->type != pin->type) continue;
            used[i] = 1;
            pairs.emplace_back(pin->number, second[i]->number);
            found = true;
        }
        if (!found) return {};
    }
    return pairs;
}

std::pair<SchSymbol*, SchSymbol*> twoUnits(std::vector<SchSymbol*>& units, int a, int b) {
    std::pair<SchSymbol*, SchSymbol*> found{};
    for (SchSymbol* unit : units) {
        if (unit->unit == a) found.first = unit;
        if (unit->unit == b) found.second = unit;
    }
    return found;
}

}  // namespace

bool sameUnits(const Schematic& schematic, const std::string& reference, int a, int b) {
    Schematic copy = schematic;
    std::vector<SchSymbol*> units;
    collect(copy, reference, units);
    const auto [first, second] = twoUnits(units, a, b);
    return a != b && first && second && !unitPairs(*first, *second).empty();
}

void swapPinsOf(Board& board, const std::string& reference, const std::string& a, const std::string& b) {
    if (a == b) throw std::invalid_argument("a pin cannot change places with itself");
    const std::set<std::string> all = twins(board.schematic, reference);
    std::vector<std::pair<std::string, std::string>> pads;
    // Looked at first, so that nothing is half done.
    for (const bool change : {false, true}) {
        for (const std::string& one : all) {
            std::vector<SchSymbol*> units;
            collect(board.schematic, one, units);
            if (units.empty()) throw std::invalid_argument("the schematic has no part " + one);
            SymbolPin *first = nullptr, *second = nullptr;
            std::vector<SymbolPin*> firsts, seconds;
            for (SchSymbol* unit : units) {
                for (SymbolPin& pin : unit->symbol.pins) {
                    if (pin.number == a) firsts.push_back(&pin), first = &pin;
                    else if (pin.number == b) seconds.push_back(&pin), second = &pin;
                }
            }
            if (!first || !second) throw std::invalid_argument(one + " has no pin " + (first ? b : a));
            if (!change) {
                if (pads.empty()) pads = padPairs(*units[0], a, b);
                continue;
            }
            for (SymbolPin* pin : firsts) pin->number = b;
            for (SymbolPin* pin : seconds) pin->number = a;
        }
    }
    swapPadNets(board, all, pads);
}

void swapUnitsOf(Board& board, const std::string& reference, int a, int b) {
    if (a == b) throw std::invalid_argument("a unit cannot change places with itself");
    const std::set<std::string> all = twins(board.schematic, reference);
    std::vector<std::pair<std::string, std::string>> pads;
    for (const bool change : {false, true}) {
        for (const std::string& one : all) {
            std::vector<SchSymbol*> units;
            collect(board.schematic, one, units);
            const auto [first, second] = twoUnits(units, a, b);
            if (!first || !second) throw std::invalid_argument(one + " has no unit " + std::to_string(first ? b : a) + " in the schematic");
            const auto pairs = unitPairs(*first, *second);
            if (pairs.empty()) throw std::invalid_argument("the units are not alike: their pins differ");
            if (!change) {
                if (pads.empty()) for (const auto& [x, y] : pairs) for (const auto& pair : padPairs(*first, x, y)) pads.push_back(pair);
                continue;
            }
            // The drawings stay with their wires; what they are called changes, and with it the pads.
            for (const auto& [x, y] : pairs) {
                for (SymbolPin& pin : first->symbol.pins) if (pin.unit != 0 && pin.number == x) { pin.number = "\x01" + y; break; }
                for (SymbolPin& pin : second->symbol.pins) if (pin.unit != 0 && pin.number == y) { pin.number = "\x01" + x; break; }
            }
            for (SchSymbol* unit : {first, second}) {
                for (SymbolPin& pin : unit->symbol.pins) if (!pin.number.empty() && pin.number.front() == '\x01') pin.number.erase(0, 1);
                for (SymbolPin& pin : unit->symbol.pins) if (pin.unit != 0) pin.unit = unit == first ? b : a;
                for (SymbolGraphic& graphic : unit->symbol.graphics) if (graphic.unit != 0) graphic.unit = unit == first ? b : a;
            }
            std::swap(first->unit, second->unit);
        }
    }
    swapPadNets(board, all, pads);
}

}  // namespace ctrleda::core
