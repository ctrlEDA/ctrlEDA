// All parts of a design in one table: their values, footprints and fields, and changes to many of them at once.
#pragma once

#include "ctrleda/core/Board.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ctrleda::core {

struct PartRow {
    std::string reference, value, footprint, symbol, sheet;
    bool doNotPlace = false;
    bool onBoardOnly = false;   // the schematic does not have it: the row is of the footprint on the board
    std::map<std::string, std::string> fields;
};
// The parts of all sheets (the units of one part are one row) and those only the board has, by reference: R2 before R10.
std::vector<PartRow> partRows(const Board& board);
// Whether a reference stands before another: letters first, then the number.
bool referenceBefore(const std::string& a, const std::string& b);
// "R1-R3, R7" for the references of a group.
std::string shortReferences(std::vector<std::string> references);

struct PartChange {
    std::string reference;
    std::optional<std::string> value, footprint;
    std::optional<bool> doNotPlace;
    std::map<std::string, std::string> fields;   // an empty text takes the field away
    bool empty() const { return !value && !footprint && !doNotPlace && fields.empty(); }
};
// Returns how many parts changed. The schematic is changed; the board follows when it is brought in line with it. A part
// only the board has is changed there.
int changeParts(Board& board, const std::vector<PartChange>& changes);

}  // namespace ctrleda::core
