#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Boards other programs keep as text, and the files of PADS, which are none. Each reads the outline with its cut-outs, the copper layers, the parts with
// their pads and drawings, the nets, tracks, vias, poured areas (poured anew here), keepouts and texts. What is not
// taken over is said in report->notes. Throws std::runtime_error when the text is no such board.

// PADS Layout: its own file (.pcb), or File → Export, "PADS ASCII" (.asc), versions 5 to VX.
void importPadsBoard(const std::string& text, core::Board& board, KicadProjectReport* report = nullptr);
// gEDA pcb and pcb-rnd in the format of gEDA (.pcb).
void importGedaBoard(const std::string& text, core::Board& board, KicadProjectReport* report = nullptr);
// P-CAD 2000 to 2006 saved as ASCII (.pcb), also what Altium and Accel EDA write as "P-CAD ASCII".
void importPcadBoard(const std::string& text, core::Board& board, KicadProjectReport* report = nullptr);

// True when the text begins as a board of one of these; for files whose ending says too little.
bool isTextBoard(const std::string& text);
// Reads the file, whichever of them it is.
core::Board importTextBoard(const std::string& path, KicadProjectReport* report = nullptr);

}  // namespace ctrleda::io
