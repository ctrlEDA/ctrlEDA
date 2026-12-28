// Which program a text file is of, and the board and the schematic of one name read together.

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include "PadsBinary.h"
#include "TextSheet.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/TextBoards.h"
#include "ctrleda/io/TextSchematics.h"

namespace ctrleda::io {

using namespace core;

namespace {

enum class Kind { None, PadsBoard, GedaBoard, PcadBoard, GedaSheet, PcadSheet, PadsSheet };

Kind kindOf(const std::string& text) {
    if (text.rfind("!PADS-POWERPCB", 0) == 0 || isPadsBinaryBoard(text)) return Kind::PadsBoard;
    if (isPadsSchematic(text)) return Kind::PadsSheet;
    if (isPcadSchematic(text)) return Kind::PcadSheet;
    if (text.substr(0, 200).find("ACCEL_ASCII") != std::string::npos) return Kind::PcadBoard;
    if (isGedaSchematic(text)) return Kind::GedaSheet;
    const std::string head = text.substr(0, 4000);
    for (const char* mark : {"\nPCB[", "\nPCB(", "\nFileVersion["}) if (("\n" + head).find(mark) != std::string::npos) return Kind::GedaBoard;
    return Kind::None;
}
bool isSheet(Kind kind) { return kind == Kind::GedaSheet || kind == Kind::PcadSheet || kind == Kind::PadsSheet; }

void readBoard(Kind kind, const std::string& text, Board& board, KicadProjectReport* report) {
    if (kind == Kind::PadsBoard) importPadsBoard(text, board, report);
    else if (kind == Kind::GedaBoard) importGedaBoard(text, board, report);
    else importPcadBoard(text, board, report);
}
Schematic readSheet(Kind kind, const std::string& path, KicadProjectReport* report) {
    if (kind == Kind::PadsSheet) return importPadsSchematic(readTextFile(path), report);
    return kind == Kind::PcadSheet ? importPcadSchematic(readTextFile(path), report) : importGedaSchematic(path, report);
}

}  // namespace

bool isTextBoard(const std::string& text) { return kindOf(text) != Kind::None; }

Board importTextBoard(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path file(path), folder = file.parent_path().empty() ? fs::path(".") : file.parent_path();
    const std::string text = readTextFile(path);
    const Kind kind = kindOf(text);
    if (kind == Kind::None) throw std::runtime_error("This is no board and no schematic of PADS, and none P-CAD or gEDA saved as text. P-CAD writes one with File > Save As, kind ASCII");
    Board board;
    board.name = file.stem().string();
    if (isSheet(kind)) board.schematic = readSheet(kind, path, report);
    else readBoard(kind, text, board, report);
    // The other half of the project: the file of the same name beside it.
    std::vector<fs::path> beside;
    std::error_code error;
    for (const fs::directory_entry& one : fs::directory_iterator(folder, error)) {
        const std::string ending = lowerCase(one.path().extension().string());
        if (one.is_regular_file(error) && one.path().filename() != file.filename() && lowerCase(one.path().stem().string()) == lowerCase(file.stem().string()) &&
            (ending == ".sch" || ending == ".pcb" || ending == ".asc" || ending == ".txt")) beside.push_back(one.path());
    }
    std::sort(beside.begin(), beside.end());
    for (const fs::path& other : beside) {
        const std::string words = readTextFile(other.string());
        const Kind found = kindOf(words);
        if (found == Kind::None || isSheet(found) == isSheet(kind)) continue;
        try {
            if (isSheet(found)) board.schematic = readSheet(found, other.string(), report);
            else {
                Schematic drawn = std::move(board.schematic);
                Board laid;
                laid.name = board.name;
                readBoard(found, words, laid, report);
                laid.schematic = std::move(drawn);
                board = std::move(laid);
            }
        } catch (const std::exception& trouble) {
            if (report) report->notes.push_back("The file beside it could not be read: " + other.filename().string() + ": " + trouble.what());
        }
        break;
    }
    return board;
}

}  // namespace ctrleda::io
