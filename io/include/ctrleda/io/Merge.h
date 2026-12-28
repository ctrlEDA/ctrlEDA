// Two versions of a board that began as one, put together: what each side changed is taken over, part by part and field by
// field, not line by line as git would. Used from the window, by agents and by git itself (a merge driver).
#pragma once

#include <map>
#include <string>
#include <vector>

namespace ctrleda::io {

struct MergeConflict {
    std::string path;                  // tells it from the others: give it back in `choices`
    std::string what;                  // "part R1 in the schematic: value"
    std::string base, ours, theirs;    // what stands there, short; "(removed)" or "(not there)"
    bool tookTheirs = false;
};
struct MergeResult {
    std::string text;                  // the board, ready to be written
    std::vector<MergeConflict> conflicts;   // changed differently on both sides; ours was taken unless chosen otherwise
    std::vector<std::string> renamed;  // "R5 -> R9": parts both sides added under one reference; theirs got another
    int fromTheirs = 0;                // changes taken over from the other side
};
// The three are the texts of board files (.ctrlboard). `choices`: by path, true to take theirs. Throws std::runtime_error
// when one of them cannot be read.
MergeResult mergeBoards(const std::string& base, const std::string& ours, const std::string& theirs, const std::map<std::string, bool>& choices = {});

}  // namespace ctrleda::io
