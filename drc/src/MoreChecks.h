#pragma once

#include <functional>
#include <string>
#include <vector>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/CustomRules.h"

namespace ctrleda::drc {

using Add = std::function<void(const char* type, const std::string& message, core::Point at, int layer, double actualMm, double requiredMm)>;

core::RuleItem ruleItem(const core::Board& board, const core::CopperItem& item);
// The checks beyond clearances and sizes: rules with conditions, pours, vias, texts, and the board against its schematic.
void moreChecks(const core::Board& board, const std::vector<core::CopperItem>& items, const core::CustomRules& custom, const Add& add);

}  // namespace ctrleda::drc
