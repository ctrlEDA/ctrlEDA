// Pieces of a design kept to be used again: a part of a schematic, with or without the way its parts were placed and
// routed on the board. A block is one file (.ctrlblock), a small board of its own.
#pragma once

#include "ctrleda/core/Board.h"
#include "ctrleda/io/KicadImport.h"

#include <map>
#include <string>
#include <vector>

namespace ctrleda::io {

struct DesignBlock {
    std::string name, description, keywords;
    core::Board board;   // its schematic and the piece of the board; no outline
    bool hasLayout() const { return !board.footprints.empty(); }
};

// What lies wholly between two corners of a sheet.
core::Schematic cutPiece(const core::Schematic& sheet, core::Point low, core::Point high);
// Makes a block of a piece of the schematic of `board` (as it is cut out of its sheet). With `layout` it takes along the
// footprints of its parts, the tracks, vias, pours, keepouts and drawings among them.
DesignBlock makeBlock(const core::Board& board, const core::Schematic& piece, const std::string& name, bool layout);
std::string writeBlock(const DesignBlock& block);
DesignBlock readBlock(const std::string& text);              // throws std::runtime_error
void saveBlock(const DesignBlock& block, const std::string& path);
DesignBlock loadBlock(const std::string& path);

struct BlockPlace {
    std::vector<int> sheet;      // the sheet it goes to
    core::Point at;              // where its upper left corner goes there
    bool asSheet = false;        // on a sheet of its own, with a box here
    std::string sheetName;       // of that sheet; empty: the name of the block
    bool layout = true;          // place and route its parts as they were, when the block knows how
    core::Point boardAt;         // where the lower left corner of the piece of the board goes
};
struct BlockReport {
    std::map<std::string, std::string> references;   // R1 of the block became R17
    int group = 0;                                   // the footprints, tracks and vias laid are one group; 0: none laid
    int tracks = 0, vias = 0;
    int left = 0;                                    // tracks and pours of inner layers this board does not have
    NetlistReport netlist;
};
// Puts a block into the board: its parts get free references. The rest of the board is brought in line with the schematic
// only as far as the parts of the block go. Throws std::runtime_error.
BlockReport insertBlock(core::Board& board, const DesignBlock& block, const BlockPlace& place, const std::map<std::string, core::Footprint>& library);

}  // namespace ctrleda::io
