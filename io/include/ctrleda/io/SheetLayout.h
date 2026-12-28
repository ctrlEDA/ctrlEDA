// The drawing on its sheet: whether it lies inside the frame, which of the papers holds it, and what does not
// fit moved to further sheets. The frame of a sheet has the size of its paper and never grows with the drawing.
#pragma once

#include "ctrleda/core/Schematic.h"

#include <string>
#include <vector>

namespace ctrleda::io {

// How many things of a sheet lie outside its frame (over the inner border, or on the title block), and
// where the first of them is.
struct OutsideFrame {
    int count = 0;
    core::Point first;
    std::string name;  // the reference of the first part outside; empty when no part is
};
OutsideFrame outsideFrame(const core::Schematic& sheet);
// One finding of the type "outside_frame" for each sheet with something outside its frame.
std::vector<core::SchProblem> outsideFrames(const core::Schematic& root);

// The smallest of the papers A4, A3, A2, A1 and A0 (laid wide) that holds the drawing, put around it. A drawing
// too large for all of them gets A0, from its upper left corner; an empty sheet gets A4.
void choosePaper(core::Schematic& sheet);
// The same for a sheet and all sheets inside it.
void choosePapers(core::Schematic& root);

// Moves what lies outside the frame of the sheet at `path` to new sheets, each with a box on this one. Things
// that are wired together, or have a frame drawn around them, stay together. Net names used on both sides
// become pins of the box, so the circuit stays the same; it is compared before and after.
struct SheetSplit {
    int moved = 0;                    // things moved (parts, wires, names, drawings...)
    std::vector<std::string> sheets;  // the names of the new sheets
    std::string trouble;              // why nothing was moved; the drawing is then as it was
};
// `name` is that of the new sheets: a number is put after it.
SheetSplit moveOutsideToNewSheets(core::Schematic& root, const std::vector<int>& path, const std::string& name = "Sheet");

}  // namespace ctrleda::io
