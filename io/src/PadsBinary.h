// The files PADS keeps for itself: .pcb of PADS Layout and .sch of PADS Logic. They are its database as it lay in memory,
// table after table. Here they are written out as the text PADS exports, and read by the readers of that text.
#pragma once

#include <functional>
#include <string>

namespace ctrleda::io {

using PadsNote = std::function<void(const std::string&)>;

bool isPadsBinaryBoard(const std::string& bytes);
std::string padsBoardAsText(const std::string& bytes, const PadsNote& note);
bool isPadsBinarySchematic(const std::string& bytes);
std::string padsSchematicAsText(const std::string& bytes);

}  // namespace ctrleda::io
