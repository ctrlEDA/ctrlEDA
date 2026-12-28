#include "ctrleda/io/Merge.h"

#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/BoardFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <set>
#include <stdexcept>

namespace ctrleda::io {

using namespace core;
using nlohmann::json;

namespace {

std::string shortText(const json* value) {
    if (!value) return "(not there)";
    if (value->is_string()) return value->get<std::string>();
    std::string text = value->dump();
    if (text.size() > 120) text = text.substr(0, 117) + "...";
    return text;
}

std::string textOf(const json& entry, const char* key) {
    const auto found = entry.find(key);
    if (found == entry.end()) return {};
    return found->is_string() ? found->get<std::string>() : found->dump();
}

// Lists whose entries are things of their own: how one is told from the others. Empty: not such a list.
std::string keyOf(const std::string& list, const json& entry) {
    if (entry.is_object()) {
        if (list == "footprints") return textOf(entry, "reference");
        if (list == "symbols") return textOf(entry, "reference") + (entry.contains("unit") ? "/" + textOf(entry, "unit") : std::string{});
        if (list == "sheets" || list == "classes" || list == "nets" || list == "length_groups" || list == "stitchings" || list == "variants" || list == "pads") return textOf(entry, "name");
        if (list == "pins") return entry.contains("number") ? textOf(entry, "number") : textOf(entry, "name");
        if (list == "zones") return textOf(entry, "name") + "|" + textOf(entry, "net") + "|" + textOf(entry, "layer");
        if (list == "power_rails") return textOf(entry, "net");
    }
    return entry.dump();
}

bool isList(const std::string& name, const json& value) {
    if (!value.is_array()) return false;
    static const std::set<std::string> sets{"wires", "buses", "no_connects", "cutouts", "nets"};
    if (sets.count(name)) return true;
    static const std::set<std::string> ordered{"stackup", "outline", "polygon", "points", "graphics", "lines", "cells"};
    return !ordered.count(name) && !value.empty() && value[0].is_object();
}

std::string kindOf(const std::string& list) {
    static const std::map<std::string, std::string> names{{"footprints", "footprint"}, {"symbols", "part"}, {"sheets", "sheet"}, {"zones", "copper pour"}, {"classes", "net class"},
                                                          {"nets", "net"}, {"pads", "pad"}, {"pins", "pin"}, {"length_groups", "length group"}, {"stitchings", "stitching"}, {"variants", "variant"}};
    const auto found = names.find(list);
    return found == names.end() ? list : found->second;
}

struct Merger {
    MergeResult& result;
    const std::map<std::string, bool>& choices;

    // What stands at a place in the three versions; null: nothing does. Returns what is to stand there, nullptr for nothing.
    std::unique_ptr<json> merge(const json* base, const json* ours, const json* theirs, const std::string& name, const std::string& path, const std::string& what) {
        const auto same = [](const json* a, const json* b) { return (!a && !b) || (a && b && *a == *b); };
        const auto take = [](const json* value) { return value ? std::make_unique<json>(*value) : nullptr; };
        if (same(ours, theirs) || same(base, theirs)) return take(ours);
        if (same(base, ours)) {
            ++result.fromTheirs;
            return take(theirs);
        }
        if (ours && theirs && ours->is_object() && theirs->is_object()) {
            json made = json::object();
            std::set<std::string> keys;
            for (const auto& [key, value] : ours->items()) keys.insert(key);
            for (const auto& [key, value] : theirs->items()) keys.insert(key);
            for (const std::string& key : keys) {
                const auto at = [&](const json* from) -> const json* {
                    if (!from || !from->is_object()) return nullptr;
                    const auto found = from->find(key);
                    return found == from->end() ? nullptr : &*found;
                };
                if (auto one = merge(at(base), at(ours), at(theirs), key, path + "/" + key, what.empty() ? key : what + ": " + key)) made[key] = std::move(*one);
            }
            return std::make_unique<json>(std::move(made));
        }
        if (ours && theirs && (isList(name, *ours) || isList(name, *theirs)) && ours->is_array() && theirs->is_array()) return mergeList(base, *ours, *theirs, name, path, what);
        // Changed on both sides, differently.
        const auto choice = choices.find(path);
        // Gone on one side and changed on the other: what was worked on stays.
        const bool usual = !ours && theirs;
        const bool wantTheirs = choice != choices.end() ? choice->second : usual;
        result.conflicts.push_back({path, what, shortText(base), base && !ours ? "(removed)" : shortText(ours), base && !theirs ? "(removed)" : shortText(theirs), wantTheirs});
        return take(wantTheirs ? theirs : ours);
    }

    std::unique_ptr<json> mergeList(const json* base, const json& ours, const json& theirs, const std::string& name, const std::string& path, const std::string& what) {
        using Entries = std::vector<std::pair<std::string, const json*>>;
        const auto entries = [&](const json& list) {
            Entries all;
            std::map<std::string, int> seen;
            for (const json& entry : list) {
                std::string key = keyOf(name, entry);
                const int n = ++seen[key];   // the same twice: two shield pads called 1
                if (n > 1) key += "#" + std::to_string(n);
                all.emplace_back(key, &entry);
            }
            return all;
        };
        static const json none = json::array();
        const Entries was = entries(base && base->is_array() ? *base : none), mine = entries(ours), other = entries(theirs);
        std::map<std::string, const json*> before, others, own;
        for (const auto& [key, entry] : was) before[key] = entry;
        for (const auto& [key, entry] : other) others[key] = entry;
        for (const auto& [key, entry] : mine) own[key] = entry;
        const auto find = [](const std::map<std::string, const json*>& in, const std::string& key) -> const json* {
            const auto found = in.find(key);
            return found == in.end() ? nullptr : found->second;
        };
        json made = json::array();
        const auto each = [&](const std::string& key) {
            const std::string kind = kindOf(name), id = key.size() > 60 ? key.substr(0, 57) + "..." : key;
            std::string told = kind + " " + id + (name == "symbols" ? " in the schematic" : name == "footprints" ? " on the board" : "");
            if (name == "pads" || name == "pins") told = what + ": " + told;
            if (auto one = merge(find(before, key), find(own, key), find(others, key), {}, path + "/" + key, told)) made.push_back(std::move(*one));
        };
        for (const auto& [key, entry] : mine) each(key);
        for (const auto& [key, entry] : other) if (!own.count(key)) each(key);
        return std::make_unique<json>(std::move(made));
    }
};

std::map<std::string, std::string> partsOf(const Board& board) {
    std::map<std::string, std::string> parts;   // what it is and where it stands
    for (const SchSymbol& symbol : flattenSchematic(board.schematic).symbols) {
        if (!symbol.symbol.power && !symbol.reference.empty() && !parts.count(symbol.reference)) parts[symbol.reference] = symbol.symbol.name + "|" + std::to_string(symbol.position.x) + "|" + std::to_string(symbol.position.y);
    }
    for (const Footprint& footprint : board.footprints) if (!footprint.reference.empty()) parts.emplace(footprint.reference, footprint.name + "|" + std::to_string(footprint.position.x) + "|" + std::to_string(footprint.position.y));
    return parts;
}

}  // namespace

MergeResult mergeBoards(const std::string& base, const std::string& ours, const std::string& theirs, const std::map<std::string, bool>& choices) {
    const auto read = [](const std::string& text, const char* which) {
        try {
            return readBoard(text);
        } catch (const std::exception& error) {
            throw std::runtime_error(std::string(which) + " cannot be read: " + error.what());
        }
    };
    const Board was = read(base, "the common version"), mine = read(ours, "this version");
    Board other = read(theirs, "the other version");
    MergeResult result;
    // Both sides added a part and called it R5: two parts, so theirs gets a reference that is free on both.
    const std::map<std::string, std::string> before = partsOf(was), own = partsOf(mine), added = partsOf(other);
    std::set<std::string> taken;
    for (const auto* parts : {&before, &own, &added}) for (const auto& [reference, what] : *parts) taken.insert(reference);
    std::map<std::string, std::string> names;
    for (const auto& [reference, what] : added) {
        const auto here = own.find(reference);
        if (before.count(reference) || here == own.end() || here->second == what || reference.front() == '#') continue;
        const std::string prefix = reference.substr(0, reference.find_first_of("0123456789?"));
        int number = 1;
        while (taken.count(prefix + std::to_string(number))) ++number;
        names[reference] = prefix + std::to_string(number);
        taken.insert(names[reference]);
        result.renamed.push_back(reference + " -> " + names[reference]);
    }
    if (!names.empty()) {
        const std::function<void(Schematic&)> rename = [&](Schematic& sheet) {
            for (SchSymbol& symbol : sheet.symbols) if (const auto found = names.find(symbol.reference); found != names.end()) symbol.reference = found->second;
            for (Schematic& child : sheet.children) rename(child);
        };
        rename(other.schematic);
        for (Footprint& footprint : other.footprints) if (const auto found = names.find(footprint.reference); found != names.end()) footprint.reference = found->second;
    }
    // All three as this version writes them, so that only what differs in them differs.
    const json a = json::parse(writeBoard(was)), b = json::parse(writeBoard(mine)), c = json::parse(writeBoard(other));
    Merger merger{result, choices};
    const std::unique_ptr<json> made = merger.merge(&a, &b, &c, {}, {}, {});
    if (!made) throw std::runtime_error("nothing is left of the board");
    result.text = writeBoard(readBoard(made->dump()));
    return result;
}

}  // namespace ctrleda::io
