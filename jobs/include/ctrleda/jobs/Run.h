// Runs the jobs of a board (ctrleda/core/Jobs.h): the files each writes, by their names, then all of them into the
// folder or the ZIP file of the output.
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Jobs.h"

namespace ctrleda::jobs {

using Files = std::map<std::string, std::string>;   // name, with folders "gerber/board.gbr" -> content

struct Around {
    std::filesystem::path boardFile;   // the outputs lie beside it; empty = the folder the program runs in
    // Jobs that run a command, or copy from outside the folder of the board, are refused unless this is set: a board
    // may come from somebody else.
    bool commands = false;
    bool stopAtFailure = false;
    // Draws what only the window can (JobKind::painted). Returns false with what went wrong.
    std::function<bool(const core::Board& board, const core::Job& job, std::string& content, std::string& problem)> paint;
    std::function<void(const core::Job& job, int number, int of)> begins;
};

struct JobResult {
    std::string id;
    bool ran = false, good = false;
    std::string message;              // what a check found, or why it failed
    std::vector<std::string> files;
};

struct OutputResult {
    bool good = false;      // every job was good and the files are written
    bool written = false;
    std::string where;      // the folder or the ZIP file
    std::string message;
    std::vector<JobResult> jobs;
};

// A check that finds something fails, and the files are written all the same; when a job cannot do its work, nothing
// is written.
OutputResult run(const core::Board& board, const core::JobSet& set, const core::JobOutput& output, const Around& around);

// One job alone, its files not written anywhere.
JobResult runJob(const core::Board& board, const core::Job& job, const Around& around, Files& files);

// ${PROJECTNAME}, ${TITLE}, ${REVISION}, ${DATE}, ${VARIANT} ... and the variables of the environment filled in.
std::string filled(const std::string& text, const core::Board& board, const Around& around, const std::string& variant = {});

// What a board is made of: its size, layers, parts, pads, holes, tracks and nets.
std::string statistics(const core::Board& board, bool asJson);

}  // namespace ctrleda::jobs
