// The electrical check of a schematic beyond the nets themselves (findSchematicNets() reports what it meets while it
// works them out): names, units, sheets, buses, and the parts against their libraries.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::core {

// What the parts are compared with; either may be left out.
struct SchLibrary {
    const std::map<std::string, SymbolDef>* symbols = nullptr;
    const std::map<std::string, Footprint>* footprints = nullptr;
};
// `pairs`: what pins that do not go together mean where it is not as usual (Rules::pinPairs).
std::vector<SchProblem> furtherSchematicProblems(const Schematic& schematic, const SchLibrary& library = {}, const std::map<std::pair<std::string, std::string>, Severity>& pairs = {});

// What it means that pins of these two types are on one net: by itself, and by the rules of a board. The types there is a
// say about, in the order KiCad shows them.
const std::vector<PinType>& pinPairTypes();
Severity usualPinPairWeight(PinType a, PinType b);
Severity pinPairWeight(const std::map<std::pair<std::string, std::string>, Severity>& pairs, PinType a, PinType b);
void setPinPairWeight(std::map<std::pair<std::string, std::string>, Severity>& pairs, PinType a, PinType b, Severity weight);

// Every kind of finding of a schematic, with what it means and its usual weight; a board's rules may give another
// one (Rules::severity, by type, as for the findings of the board).
struct SchCheckType {
    const char* type;
    const char* meaning;
    Severity severity;
};
const std::vector<SchCheckType>& schematicCheckTypes();
Severity schematicSeverityOf(const Rules& rules, const std::string& type);

// The findings of the whole check - nets, grid, names, libraries - by the rules of the board: those to be ignored
// or looked at already are left out. `more` are findings of others (the frame of the sheet), weighed as well.
std::vector<SchProblem> checkSchematicOf(const Board& board, const SchLibrary& library = {}, std::vector<SchProblem> more = {});

}  // namespace ctrleda::core
