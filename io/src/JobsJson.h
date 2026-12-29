// The jobs as they stand in a board file and in a file of their own.
#pragma once

#include <nlohmann/json.hpp>

#include "ctrleda/core/Jobs.h"

namespace ctrleda::io {

nlohmann::json jobsJson(const core::JobSet& set);
core::JobSet jobsFrom(const nlohmann::json& j);

}  // namespace ctrleda::io
