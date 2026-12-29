#pragma once

#include <string>

#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

// Schematics other programs keep as text. Each reads the parts with their symbols, values, footprints and fields, the
// wires, buses and net names, supplies, open pins, texts and drawings. Further pages become sheets inside the first
// one. What is not taken over is said in report->notes. Throws std::runtime_error when it is no such schematic.

// gEDA gschem and Lepton EDA (.sch). The symbols are taken from the file, the folders of the project (gafrc, gschemrc,
// lepton.conf, "sym"), an installed gEDA, or the standard ones that come with the program. A symbol with source=
// becomes a sheet box; pages listed in a project file of gsch2pcb are read together.
core::Schematic importGedaSchematic(const std::string& path, KicadProjectReport* report = nullptr);
bool isGedaSchematic(const std::string& text);

// P-CAD 2000 to 2006 saved as ASCII (.sch), also what Altium writes so. Its nets are taken by their names and compared
// with the netlist in the file.
core::Schematic importPcadSchematic(const std::string& text, KicadProjectReport* report = nullptr);
bool isPcadSchematic(const std::string& text);

// PADS Logic: its own file (.sch), or File, Export, "PADS ASCII" (.txt, .asc), versions 5 to VX, also what Pulsonix writes so. Its nets are
// compared with the pins the file lists for each of them.
core::Schematic importPadsSchematic(const std::string& text, KicadProjectReport* report = nullptr);
bool isPadsSchematic(const std::string& text);

}  // namespace ctrleda::io
