#pragma once

#include <string>

#include "ctrleda/core/Board.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Boards and schematics of Easy-PC and DesignSpark PCB (.pcb, .sch) as the programs keep them. Throw std::runtime_error;
// the board is then as it was. A schematic is one sheet.
void importEasyPcBoard(const std::string& bytes, core::Board& board, KicadProjectReport* report = nullptr);
core::Schematic importEasyPcSchematic(const std::string& bytes, KicadProjectReport* report = nullptr);
// Whether the file is one of the two. The whole of it is needed: what it is stands inside.
bool isEasyPcBoard(const std::string& bytes);
bool isEasyPcSchematic(const std::string& bytes);

// A project: a project file (.prj) with its board and its schematics, or a board or a schematic and what stands beside it
// under the same name. Throws std::runtime_error.
core::Board importEasyPcProject(const std::string& path, KicadProjectReport* report = nullptr);
bool isEasyPcProject(const std::string& bytes);

}  // namespace ctrleda::io
