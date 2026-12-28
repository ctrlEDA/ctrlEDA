#pragma once

#include "ctrleda/mcp/Session.h"

class QWidget;

// The vias that join the pours of a net all over the board, and the rows of vias that guard tracks: each kept by its
// name, changed, laid anew or taken away.
void editStitchings(QWidget* parent, ctrleda::mcp::Session& session);
