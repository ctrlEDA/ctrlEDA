#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// A design of OrCAD Capture (.dsn), versions 7 to 17.4: the binary file as Capture saves it. All sheets come over, with
// sheets in sheets, and the nets are compared with those the file keeps for each pin. Throws std::runtime_error.
core::Schematic importOrcadSchematic(const std::string& bytes, KicadProjectReport* report = nullptr);
// Whether the bytes are such a design: .dsn is also a text for autorouters (Specctra).
bool isOrcadSchematic(const std::string& bytes);

// A project of Cadence: the schematic of OrCAD Capture (.dsn) or the board of Allegro (.brd), and the other one when it
// stands beside it under the same name. Throws std::runtime_error.
core::Board importCadenceProject(const std::string& path, KicadProjectReport* report = nullptr);

}  // namespace ctrleda::io
