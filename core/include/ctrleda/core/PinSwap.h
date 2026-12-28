// Pins of a part that change places (the inputs of a gate, the two ends of a resistor), whole gates that do, and pins
// whose numbers are not those of the pads.
#pragma once

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Schematic.h"

#include <string>
#include <vector>

namespace ctrleda::core {

// The pads a pin of a part goes to. Usually those of its number (one pin may stand for several: "[1,2]", "[9-12]"); the
// field "pin_map" of the part says otherwise: "1=A1 2=[A2,A3] 3=-" (a - is a pin without a pad).
inline constexpr const char* kPinMapField = "pin_map";
std::vector<std::string> padsOfPin(const SchSymbol& symbol, const std::string& number);
std::map<std::string, std::string> readPinMap(const std::string& text);
std::string writePinMap(const std::map<std::string, std::string>& map);

struct SwapPin {
    std::string number, name, net;   // the net as in the schematic; empty: not connected
    int unit = 1;
    PinType type = PinType::Unspecified;
};
// The pins of a part, of all its units that are placed, by number.
std::vector<SwapPin> swapPins(const Schematic& schematic, const std::string& reference);
// Which units of a part can change places: they have the same pins (names and types) in the same places.
bool sameUnits(const Schematic& schematic, const std::string& reference, int a, int b);

// Two pins change places: what was wired to one is wired to the other now, in the schematic (the numbers of the two pins
// of the drawn part change) and on the board (the nets of their pads). Tracks stay; the board's check tells where one leads
// to the wrong pad now. On a sheet that is used several times the parts of all its uses change. Throws
// std::invalid_argument with the reason when it cannot be.
void swapPinsOf(Board& board, const std::string& reference, const std::string& a, const std::string& b);
void swapUnitsOf(Board& board, const std::string& reference, int a, int b);

}  // namespace ctrleda::core
