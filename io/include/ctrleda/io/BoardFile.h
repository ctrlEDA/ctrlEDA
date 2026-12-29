#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Shelf.h"

namespace ctrleda::io {

// A .ctrlboard file is JSON text: readable, friendly to version control and
// easy for other programs to produce. Lengths are whole nanometres.
// The functions throw std::runtime_error with a message for the user.

std::string writeBoard(const core::Board& board);
core::Board readBoard(const std::string& text);

void saveBoard(const core::Board& board, const std::string& path);
core::Board loadBoard(const std::string& path);

// A .ctrllib file: a library of footprints and schematic symbols in the same JSON form.
// With `withModels` the 3D models are written into the file; without, the
// footprints only name them and the models go to a .ctrlmodels file beside
// it (ModelFile.h), which suits large libraries.
std::string writeLibrary(const std::vector<core::Footprint>& footprints,
                         const std::vector<core::SymbolDef>& symbols = {}, bool withModels = true);
std::vector<core::Footprint> readLibrary(const std::string& text);
std::vector<core::SymbolDef> readLibrarySymbols(const std::string& text);
// Both at once: the file is read through a single time, which matters for a library of many megabytes.
void readLibraryParts(const std::string& text, std::vector<core::Footprint>& footprints, std::vector<core::SymbolDef>& symbols);
// The parts of a library file found but not read: each is read when it is used first, from the text, which is kept.
// A file that holds 3D models itself or is not written a part to a line is read whole at once. Throws
// std::runtime_error when the file is damaged.
struct LibraryIndex {
    std::vector<std::shared_ptr<core::ShelfPart<core::Footprint>>> footprints;
    std::vector<std::shared_ptr<core::ShelfPart<core::SymbolDef>>> symbols;
};
LibraryIndex indexLibrary(std::string text);

// A .ctrlframe file: a frame of a schematic sheet (border and title block), to
// keep and to pass on.
std::string writeFrame(const core::FrameTemplate& frame);
core::FrameTemplate readFrame(const std::string& text);

std::string readTextFile(const std::string& path);
void writeTextFile(const std::string& path, const std::string& text);

}  // namespace ctrleda::io
