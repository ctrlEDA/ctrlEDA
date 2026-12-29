// Rules of the board with conditions, written in the language of KiCad's custom rules (.kicad_dru), so that a
// file of KiCad can be taken as it is:
//
//   (rule "mains"
//      (condition "A.NetClass == 'HV' && B.NetClass != 'HV'")
//      (constraint creepage (min 6mm))
//      (constraint clearance (min 3mm)))
//
// The last rule that fits has the say, as in KiCad. A rule stands in place of the limits of the board and of the
// net classes, wider or tighter.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::core {

struct CopperItem;

// What a condition is asked about: A, or B.
struct RuleItem {
    enum class Kind { None, Track, Via, Pad, Zone, Footprint, Text, Graphic, Hole };
    Kind kind = Kind::None;
    int index = -1;     // in the board: the track, via, zone, footprint (also of a pad or a text) or drawing
    int padIndex = -1;  // the pad of the footprint
    int net = 0;
    int layer = -1;     // copper layer; -1 = more than one, or none
    Shape shape;        // where it is, for the questions about areas and courtyards
    const FootprintGraphic* graphic = nullptr;  // Text and Graphic
    std::string text = {};                      // Text: as it is written
};

struct RuleConstraint {
    std::string type;                    // "clearance", "track_width", "disallow"...
    std::optional<double> min, opt, max; // nm; degrees for track_angle; a count for via_count and min_resolved_spokes; ps when `time`
    bool time = false;
    std::vector<std::string> items;      // of "disallow": "track", "via"...; of "zone_connection": "solid"...
    std::string test;                    // of "assertion": the expression
    std::string rule;                    // the name of the rule it stands in
    std::optional<Severity> severity;
};

// What each type of constraint is called in the window and what it limits.
struct ConstraintType {
    const char* type;
    const char* meaning;
    enum class Value { Length, Count, Angle, Items, Connection, Test, LengthOrTime } value;
    bool min, opt, max;   // which of the three it takes
    bool pair;            // between two things: A and B
};
const std::vector<ConstraintType>& constraintTypes();

class CustomRules {
public:
    // Throws std::runtime_error saying the line and what is wrong.
    explicit CustomRules(const std::string& text);
    CustomRules() = default;
    bool empty() const { return m_rules.empty(); }
    bool has(const std::string& type) const;
    // The largest value any rule gives for the type, 0 when none does.
    double widest(const std::string& type) const;
    // The constraint of this type that holds for A (and B, tried both ways round), or nullptr. `layer` is the
    // copper layer it is asked on, -1 for none in particular.
    const RuleConstraint* find(const Board& board, const std::string& type, const RuleItem& a, const RuleItem* b = nullptr, int layer = -1) const;
    // All that hold, the last one first (for disallow and assertion every rule counts by itself).
    std::vector<const RuleConstraint*> all(const Board& board, const std::string& type, const RuleItem& a, const RuleItem* b = nullptr, int layer = -1) const;
    // True when the test of an assertion holds.
    static bool holds(const Board& board, const std::string& test, const RuleItem& a);
    // The clearances of rules whose conditions name only nets and net classes: the routers and the pours keep these too.
    std::vector<PairClearance> netClearances() const;

    struct Rule {
        std::string name, condition, layer;   // layer: "outer", "inner", a name with * or empty
        std::optional<Severity> severity;
        std::vector<RuleConstraint> constraints;
        std::shared_ptr<const struct RuleTest> test;
    };
    const std::vector<Rule>& rules() const { return m_rules; }

private:
    std::vector<Rule> m_rules;
};

// Puts the text of the rules into the rules of the board, with the clearances the routers take from it. An empty
// text takes them away. Throws as CustomRules().
void setCustomRules(Rules& rules, const std::string& text);
// The rules of a board, read once and kept while their text is the same. A text that cannot be read gives none.
const CustomRules& customRulesOf(const Board& board);
// A piece of copper, a pad of the board as an item to ask rules about.
RuleItem ruleItem(const CopperItem& item);
RuleItem padItem(const Board& board, const Footprint& footprint, const Pad& pad);
// The classes of parts a footprint of the board is in: those the schematic gives it and those of Rules::partClasses.
std::set<std::string> partClassesOf(const Board& board, int footprint);
// What is wrong with the condition of a class of parts; empty when it can be read.
std::string partClassProblem(const PartClass& partClass);
// One rule as text, from what the window for rules asks for.
// A text of rules with those that cannot be read turned into remarks; `left` gets what is wrong with each of them.
std::string readableRules(const std::string& text, std::vector<std::string>* left = nullptr);
std::string customRuleText(const CustomRules::Rule& rule);

}  // namespace ctrleda::core
