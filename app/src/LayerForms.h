#pragma once

#include "ctrleda/core/Board.h"

class QWidget;

// The copper of a pad with a hole, or of a via, on the layers where it is not as on its near side: another shape or size, or
// none. `copperLayers`: of the board, 0 in the library, where a footprint does not know its board yet. True when it changed.
bool editLayerForms(QWidget* parent, ctrleda::core::Pad& pad, int copperLayers);
bool editLayerForms(QWidget* parent, ctrleda::core::Via& via, int copperLayers);
