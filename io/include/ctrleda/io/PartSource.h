#pragma once

#include <map>
#include <string>
#include <vector>

#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/Shelf.h"

namespace ctrleda::io {

// Parts from a database or from a server: a company keeps its parts in a table, and each row names a symbol, a
// footprint and the values of the part. The settings are the files of KiCad (.kicad_dbl, .kicad_httplib), read and
// written as they are. Who fetches the rows (the window) is not a matter of this file.
struct PartSource {
    enum class Kind { Sqlite, Odbc, Access, Web };
    struct Column {
        std::string column;   // in the table
        std::string field;    // of the part: Value, MPN, Datasheet ...
        bool operator==(const Column&) const = default;
    };
    struct Table {
        std::string name;     // for people
        std::string table;
        std::string key;      // the columns that say what the part is called, its symbol and its footprint
        std::string symbols, footprints;
        std::string pins, description, keywords, footprintFilters;   // may be empty
        std::vector<Column> columns;
        bool operator==(const Table&) const = default;
    };
    Kind kind = Kind::Sqlite;
    std::string name, description;
    // A database: the file (Sqlite, Access), or a source of ODBC by its name, or a whole connection string.
    std::string path, dsn, connection, user, password;
    int timeout = 10;         // seconds
    std::vector<Table> tables;
    // A server: where it is, and what it lets in with.
    std::string url, version = "v1", token;
    std::string text;         // the file it was read from: what is not known here stays when it is written
};

// Throws std::runtime_error when the text is no such file. `folder` stands for ${CWD}.
PartSource readPartSource(const std::string& text);
std::string writePartSource(const PartSource& source);
// "Driver={SQLite3};Database=${CWD}/parts.sqlite" is a file the program opens itself: Sqlite with its path. The
// places ${CWD} stands for `folder`.
PartSource atHome(PartSource source, const std::string& folder);

// A part as the source has it.
struct SourcePart {
    std::string id;                          // its key, or its number at the server
    std::string name;                        // what it is called in the library
    std::string group;                       // the table or category
    std::vector<std::string> symbols;        // "Library:Symbol"; the first that is there is taken
    std::vector<std::string> footprints;
    std::string description, keywords;
    std::vector<std::pair<std::string, std::string>> fields;   // as the source calls them, in its order
    std::string pins;                        // JSON of KiCad: which pin goes to which pads
};

// A row of a table: column -> text.
SourcePart partOfRow(const PartSource::Table& table, const std::map<std::string, std::string>& row);

// The answers of a server.
struct SourceGroup {
    std::string id, name;
};
std::vector<SourceGroup> groupsOf(const std::string& json);   // categories.json
std::vector<SourcePart> partsOfGroup(const std::string& json, const std::string& group, std::vector<bool>* complete = nullptr);   // parts/category/<id>.json
SourcePart partOfAnswer(const std::string& json, const std::string& group);   // parts/<id>.json
std::string sourceAddress(const PartSource& source, const std::string& what = {});   // https://.../v1/<what>

// The parts made into parts of the library: each the symbol it names, with the name, footprint and fields of the part.
// `symbols`: what there is to take from, by name; "Device:R" is found as R. Parts whose symbol is not there are left
// out and told in `notes`, one line for each symbol. A name that is taken - by two parts of the source, or by a part of
// another library in `symbols` - gets its table before it.
std::vector<core::SymbolDef> partsForLibrary(const std::vector<SourcePart>& parts, const core::Symbols& symbols, std::vector<std::string>* notes = nullptr);

}  // namespace ctrleda::io
