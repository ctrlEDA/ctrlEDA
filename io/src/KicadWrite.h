// What the two writers of KiCad files share.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::io::kicad {

inline std::string quoted(const std::string& text) {
    std::string made = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') made += '\\', made += c;
        else if (c == '\n') made += "\\n";
        else if (c != '\r') made += c;
    }
    return made + "\"";
}

// Nanometres as millimetres, exactly: 1270000 is 1.27.
inline std::string mm(core::Coord value) {
    const bool minus = value < 0;
    const std::uint64_t all = minus ? 0 - static_cast<std::uint64_t>(value) : static_cast<std::uint64_t>(value);
    char part[16];
    std::snprintf(part, sizeof part, "%06llu", static_cast<unsigned long long>(all % 1'000'000));
    std::string tail = part;
    while (!tail.empty() && tail.back() == '0') tail.pop_back();
    return (minus && all ? "-" : "") + std::to_string(all / 1'000'000) + (tail.empty() ? "" : "." + tail);
}

inline std::string number(double value) {
    char text[40];
    std::snprintf(text, sizeof text, "%.6f", value);
    std::string made = text;
    while (made.back() == '0') made.pop_back();
    if (made.back() == '.') made.pop_back();
    return made == "-0" ? "0" : made;
}

// An angle from 0 to 360.
inline double turn(double degrees) {
    const double made = std::fmod(std::fmod(degrees, 360.0) + 360.0, 360.0);
    return made > 359.9999995 ? 0 : made;
}

// The same number for the same thing each time the project is written, so that a new export differs from the last only
// where the design does.
inline std::string uuid(const std::string& of) {
    std::uint64_t a = 14695981039346656037ull, b = 1099511628211ull * 31 + 7;
    for (unsigned char c : of) {
        a = (a ^ c) * 1099511628211ull;
        b = (b + c) * 6364136223846793005ull + 1442695040888963407ull;
        b ^= b >> 29;
    }
    a ^= a >> 32, a *= 0xd6e8feb86659fd93ull, a ^= a >> 32;
    char text[40];
    std::snprintf(text, sizeof text, "%08x-%04x-4%03x-%04x-%012llx", static_cast<unsigned>(a >> 32), static_cast<unsigned>((a >> 16) & 0xffff), static_cast<unsigned>(a & 0xfff),
                  static_cast<unsigned>(0x8000 | ((b >> 48) & 0x3fff)), static_cast<unsigned long long>(b & 0xffffffffffffull));
    return text;
}

struct Out {
    int version;
    std::vector<std::string>* notes;
    std::set<std::string> said;
    std::string project;
    void note(const std::string& words) { if (notes && said.insert(words).second) notes->push_back(words); }
    // (tstamp X) up to KiCad 7 on a board, (uuid "X") since.
    std::string id(const std::string& of) const { return version >= 8 ? " (uuid \"" + uuid(of) + "\")" : " (tstamp " + uuid(of) + ")"; }
    // A word up to KiCad 7 or 8, a yes or no since.
    static std::string flag(const char* word, bool withYes) { return withYes ? std::string(" (") + word + " yes)" : std::string(" ") + word; }
};

// Names of a library, as KiCad allows them.
inline std::string itemName(std::string name) {
    for (char& c : name) if (c == ':' || c == '/' || c == '"' || static_cast<unsigned char>(c) < 32) c = '_';
    return name.empty() ? "unnamed" : name;
}
// A field under the name KiCad gives it.
inline std::string fieldName(const std::string& name) {
    return name == "datasheet" ? "Datasheet" : name == "description" ? "Description" : name == "mpn" ? "MPN" : name == "manufacturer" ? "Manufacturer" : name;
}

// The schematic: its files, and by reference the path of each part ("/sheet/symbol") and its sheet's name and file.
struct Placed {
    std::string path, sheetName, sheetFile;
};
void writeSchematic(const core::Board& board, Out& out, std::map<std::string, std::string>& files, std::map<std::string, Placed>& parts);
// A net of the board as the schematic of KiCad calls it.
std::string netName(const core::Board& board, const std::string& name, const std::set<std::string>& everywhere);
std::set<std::string> namesEverywhere(const core::Schematic& schematic);

}  // namespace ctrleda::io::kicad
