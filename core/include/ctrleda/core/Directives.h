// What a drawing says of the board beside the circuit: a net class written on a wire, and an area around a piece of the
// schematic that gives its nets a class, its parts a class of parts, or leaves its parts out.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "ctrleda/core/Schematic.h"

namespace ctrleda::core {

struct Directives {
    std::map<std::string, std::string> netClasses;                 // name of a net -> its class, or several: "HV, SLOW"
    std::map<std::string, std::set<std::string>> partClasses;      // reference -> classes, those of its field too
    std::set<std::string> notPlaced;                               // references
    std::vector<SchProblem> problems;                              // "directive_loose"
    bool empty() const { return netClasses.empty() && partClasses.empty() && notPlaced.empty(); }
};
Directives directivesOf(const Schematic& root);
Directives directivesOf(const Schematic& root, const SchConnectivity& known);

// The field in which a part names its class itself, as KiCad calls it.
inline constexpr const char* kPartClassField = "Component Class";
// The corners of a drawing that is an area (a rectangle or a polygon); empty for any other.
std::vector<Point> areaCorners(const SymbolGraphic& drawing);
// What is written at an area: "class HV, parts POWER, not placed".
std::string areaText(const SymbolGraphic& drawing);

}  // namespace ctrleda::core
