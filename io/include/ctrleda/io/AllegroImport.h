#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Boards of Cadence Allegro (and OrCAD PCB Editor) as the program itself keeps them (.brd, binary), version 16.0 to
// 19.0: the outline with its cut-outs, the copper layers, the parts with their pads and drawings, nets, tracks, vias,
// poured areas (poured anew here), copper shapes, keepouts, texts and the widths and clearances of the constraint
// sets. What is not taken over is said in report->notes. Throws std::runtime_error when the bytes are no such board.
void importAllegroBoard(const std::string& bytes, core::Board& board, KicadProjectReport* report = nullptr);

// The board in the file of that path, called as the file is.
core::Board importAllegroProject(const std::string& path, KicadProjectReport* report = nullptr);

// True when the first bytes (some hundred are enough) are of an Allegro board of any version; EAGLE, too, writes .brd.
bool isAllegroBoard(const std::string& head);

}  // namespace ctrleda::io
