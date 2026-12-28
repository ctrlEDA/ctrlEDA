#pragma once

#include "ctrleda/mcp/Session.h"

#include <QString>

class QWidget;

// The pins of a part with their nets and pads: two pins or two alike units change places, and pins get pads of other
// names. In the schematic and on the board at once.
void editPartPins(QWidget* parent, ctrleda::mcp::Session& session, const QString& reference);
