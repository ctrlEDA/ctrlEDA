#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Boards of CADSTAR as an archive (.cpa, File > Export > PCB Archive): parts, nets, routes, vias, templates of poured
// copper, areas, texts. Throws std::runtime_error; the board is then as it was.
void importCadstarBoard(const std::string& text, core::Board& board, KicadProjectReport* report = nullptr);
// Schematics of CADSTAR as an archive (.csa): all sheets with symbols, gates of one part, buses, blocks, supplies and
// signal references. The nets of the drawing are compared with those of the file. Throws std::runtime_error.
core::Schematic importCadstarSchematic(const std::string& text, KicadProjectReport* report = nullptr);
// Whether a file that begins so is one of the two.
bool isCadstarBoard(const std::string& head);
bool isCadstarSchematic(const std::string& head);

// A project of CADSTAR: the board (.cpa) or the schematic (.csa), and the other one when it stands beside it under the
// same name. Throws std::runtime_error.
core::Board importCadstarProject(const std::string& path, KicadProjectReport* report = nullptr);

}  // namespace ctrleda::io
