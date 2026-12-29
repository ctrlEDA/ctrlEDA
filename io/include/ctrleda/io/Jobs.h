#pragma once

#include <string>
#include <vector>

#include "ctrleda/core/Jobs.h"

namespace ctrleda::io {

// A set of jobs as a file of its own (.ctrljobs, JSON), to take it to another board. Reads a .kicad_jobset too:
// jobs of KiCad that are done here under another name are translated, others keep their name and are told in
// `notes`. Throws std::runtime_error when the text is neither.
std::string writeJobs(const core::JobSet& set);
core::JobSet readJobs(const std::string& text, std::vector<std::string>* notes = nullptr);

}  // namespace ctrleda::io
