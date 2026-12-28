// Codes a machine reads - QR, Data Matrix, Code 128, Code 39 - as shapes for the silkscreen, the copper or the mask of a board.
#pragma once

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Logo.h"

#include <string>
#include <vector>

namespace ctrleda::core {

const char* barcodeKindName(Barcode::Kind kind);                       // "qr", "datamatrix", "code128", "code39"
bool barcodeKindNamed(const std::string& name, Barcode::Kind& kind);

// The cells of a code, row by row from the top, true = printed; a bar code is one row. Throws std::invalid_argument with
// the reason when the text cannot be put into it.
std::vector<std::vector<bool>> barcodeCells(Barcode::Kind kind, const std::string& text, int errorLevel = 1);

// As shapes around 0, 0, not turned and not mirrored; `text` is what it says now (its variables filled in).
Logo barcodeShapes(const Barcode& code, const std::string& text);

// What stands in the code: ${NAME}, ${REVISION}, ${DATE} and the fields of the sheet of the schematic are filled in.
std::string barcodeText(const Board& board, const std::string& text);

// Puts it on the board as one group and keeps what it says with the board. Returns the index in board.barcodes.
int addBarcode(Board& board, Barcode code, Point centre, double degrees);
// Draws one anew where it is now, after its settings were changed.
void redrawBarcode(Board& board, int index);
// After any change: codes whose drawings are gone are forgotten, those whose text says something else now are drawn anew.
void refreshBarcodes(Board& board);
// The code a drawing of the board belongs to, or -1; where its middle is and how it is turned now.
int barcodeOfDrawing(const Board& board, int drawing);
Point barcodeCentre(const Board& board, int index);
double barcodeAngle(const Board& board, int index);

}  // namespace ctrleda::core
