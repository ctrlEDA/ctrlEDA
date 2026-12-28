#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Boards of DipTrace (.dip) as the program itself keeps them: the outline, the copper layers, the parts with their pads,
// holes and drawings, nets, tracks, vias, poured areas (poured anew here), texts and the classes of nets. What is not
// taken over is said in report->notes. Throws std::runtime_error when the bytes are no such board.
void importDiptraceBoard(const std::string& bytes, core::Board& board, KicadProjectReport* report = nullptr);

// Whether the first bytes are of a board of DipTrace.
bool isDiptraceBoard(const std::string& head);

// Schematics of DipTrace (.dch): all sheets with their parts, wires, buses, net ports and texts. The nets of the drawing
// are compared with those the file lists. Throws std::runtime_error.
core::Schematic importDiptraceSchematic(const std::string& bytes, KicadProjectReport* report = nullptr);
bool isDiptraceSchematic(const std::string& head);

// A project of DipTrace: the board (.dip) or the schematic (.dch), and the other one when it stands beside it under the
// same name. Throws std::runtime_error.
core::Board importDiptraceProject(const std::string& path, KicadProjectReport* report = nullptr);

}  // namespace ctrleda::io
