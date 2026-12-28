// Vias that join the pours of a net on several layers all over the board (stitching), or stand in rows beside the
// tracks of other nets (a guard, a shield), as KiCad's via stitching and guard zones.
#pragma once

#include "ctrleda/core/Board.h"

namespace ctrleda::core {

// Lays the vias of one stitching anew: those it had are taken away first. A via stands only where the pours of its net
// lie on two copper layers at least, keeps every clearance of the board, and stays out of pads and keepouts.
// Returns how many there are now. The pours should be filled; pour them again after it.
int stitch(Board& board, const Board::Stitching& how);
// All stitchings kept with the board.
int stitchAll(Board& board);
// Takes the vias of a stitching away (all of them with an empty name).
int removeStitching(Board& board, const std::string& name = {});

}  // namespace ctrleda::core
