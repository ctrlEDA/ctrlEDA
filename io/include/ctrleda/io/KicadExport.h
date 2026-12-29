#pragma once

#include <map>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::io {

// The design as a project of KiCad: <name>.kicad_pro, .kicad_pcb, .kicad_sch with a file for each sheet inside, and
// .kicad_dru for rules with conditions - by their names. `version` is that of KiCad the files are written for: 6, 7, 8
// or 9; a newer KiCad reads them too. What that version, or KiCad, cannot hold is told in `notes`, one line each.
//
// Symbols and footprints lie in the files themselves, under a library called ctrlEDA that KiCad need not have. Pours are
// written without their fill: KiCad pours them with B (Edit > Fill All Zones).
std::map<std::string, std::string> kicadProjectFiles(const core::Board& board, const std::string& name, int version = 8, std::vector<std::string>* notes = nullptr);

// Writes them beside each other: `path` is that of the .kicad_pro, its name is that of the project. Files that are there
// already are written over only when `replace` says so; otherwise it throws and names them. Returns the paths written.
std::vector<std::string> writeKicadProject(const core::Board& board, const std::string& path, int version = 8, bool replace = false, std::vector<std::string>* notes = nullptr);
// Those of its files that are there already, by their names.
std::vector<std::string> kicadFilesThere(const core::Board& board, const std::string& path, int version = 8);

// The versions there are, the oldest first.
const std::vector<int>& kicadVersions();

}  // namespace ctrleda::io
