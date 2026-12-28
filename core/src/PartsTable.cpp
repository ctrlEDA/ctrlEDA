#include "ctrleda/core/PartsTable.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>

namespace ctrleda::core {

namespace {

std::pair<std::string, long> split(const std::string& reference) {
    std::size_t at = reference.size();
    while (at > 0 && std::isdigit(static_cast<unsigned char>(reference[at - 1]))) --at;
    const std::string digits = reference.substr(at);
    return {reference.substr(0, at), digits.empty() || digits.size() > 9 ? -1 : std::stol(digits)};
}

bool isPart(const SchSymbol& symbol) { return !symbol.symbol.power && !symbol.reference.empty() && symbol.reference.front() != '#'; }

}  // namespace

bool referenceBefore(const std::string& a, const std::string& b) {
    const auto x = split(a), y = split(b);
    return x != y ? x < y : a < b;
}

std::string shortReferences(std::vector<std::string> references) {
    std::sort(references.begin(), references.end(), referenceBefore);
    std::string text;
    for (std::size_t i = 0; i < references.size();) {
        const auto [prefix, first] = split(references[i]);
        std::size_t end = i + 1;
        while (first >= 0 && end < references.size() && split(references[end]) == std::pair{prefix, first + static_cast<long>(end - i)}) ++end;
        if (!text.empty()) text += ", ";
        text += references[i];
        if (end - i > 2) text += "-" + references[end - 1];
        else if (end - i == 2) text += ", " + references[end - 1];
        i = end;
    }
    return text;
}

std::vector<PartRow> partRows(const Board& board) {
    std::vector<PartRow> rows;
    std::set<std::string> seen;
    for (const std::vector<int>& path : sheetPaths(board.schematic)) {
        const Schematic* sheet = board.schematic.sheetAt(path);
        if (!sheet) continue;
        const std::string name = path.empty() ? std::string{} : sheetPathName(board.schematic, path);
        for (const SchSymbol& symbol : sheet->symbols) {
            if (!isPart(symbol) || !seen.insert(symbol.reference).second) continue;
            rows.push_back({symbol.reference, symbol.value, symbol.footprint, symbol.symbol.name, name, symbol.doNotPlace, false, symbol.fields});
        }
    }
    for (const Footprint& footprint : board.footprints) {
        if (footprint.reference.empty() || !seen.insert(footprint.reference).second) continue;
        rows.push_back({footprint.reference, footprint.value, footprint.name, {}, {}, footprint.doNotPlace, true, footprint.fields});
    }
    std::sort(rows.begin(), rows.end(), [](const PartRow& a, const PartRow& b) { return referenceBefore(a.reference, b.reference); });
    return rows;
}

int changeParts(Board& board, const std::vector<PartChange>& changes) {
    std::map<std::string, const PartChange*> of;
    for (const PartChange& change : changes) if (!change.empty()) of[change.reference] = &change;
    std::set<std::string> done;
    const auto fieldsInto = [](std::map<std::string, std::string>& fields, const PartChange& change) {
        for (const auto& [key, value] : change.fields) {
            if (value.empty()) fields.erase(key);
            else fields[key] = value;
        }
    };
    for (const std::vector<int>& path : sheetPaths(board.schematic)) {
        Schematic* sheet = board.schematic.sheetAt(path);
        bool changed = false;
        for (SchSymbol& symbol : sheet->symbols) {
            const auto found = of.find(symbol.reference);
            if (found == of.end() || !isPart(symbol)) continue;
            const PartChange& change = *found->second;
            if (change.value) symbol.value = *change.value;
            if (change.footprint) symbol.footprint = *change.footprint;
            if (change.doNotPlace) symbol.doNotPlace = *change.doNotPlace;
            fieldsInto(symbol.fields, change);
            done.insert(symbol.reference);
            changed = true;
        }
        // A sheet used several times has one drawing: its other uses change too.
        if (changed && !path.empty()) repeatSheets(board.schematic, path);
    }
    for (Footprint& footprint : board.footprints) {
        const auto found = of.find(footprint.reference);
        if (found == of.end() || done.count(footprint.reference)) continue;
        const PartChange& change = *found->second;
        if (change.value) footprint.value = *change.value;
        if (change.doNotPlace) footprint.doNotPlace = *change.doNotPlace;
        fieldsInto(footprint.fields, change);
        done.insert(footprint.reference);
    }
    return static_cast<int>(done.size());
}

}  // namespace ctrleda::core
