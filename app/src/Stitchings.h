#pragma once

#include "ctrleda/mcp/Session.h"

class QWidget;

// The vias that join the pours of a net all over the board, and the rows of vias that guard tracks: each kept by its
// name, changed, laid anew or taken away.
void editStitchings(QWidget* parent, ctrleda::mcp::Session& session);
// Takes the pads nothing comes to off the inner layers, of vias and of pads with a plated hole, or puts them back.
void editInnerPads(QWidget* parent, ctrleda::mcp::Session& session);
