#include "ctrleda/core/Jobs.h"

#include <algorithm>

namespace ctrleda::core {

const std::vector<JobKind>& jobKinds() {
    using K = JobOption::Kind;
    static const JobOption file{"file", "Name of the file", K::Text, ""};
    static const JobOption folder{"folder", "Into the folder", K::Text, ""};
    static const JobOption variant{"variant", "Assembly variant", K::Text, ""};
    static const JobOption show{"show", "What is told", K::Choice, "all", {{"all", "Errors and warnings"}, {"errors", "Errors only"}, {"warnings", "Warnings only"}}};
    static const JobOption fail{"fail", "Fails when there is something to tell", K::Switch, "yes"};
    static const JobOption format{"format", "Written as", K::Choice, "text", {{"text", "Text"}, {"json", "JSON"}}};
    static const JobOption colours{"colours", "Colours", K::Choice, "white", {{"white", "In colour on white"}, {"black", "Black on white"}, {"screen", "As on the screen"}}};
    static const std::vector<JobKind> kinds{
        {"check_schematic", "Check the schematic", false, {show, fail, format, file}},
        {"check_board", "Check the rules of the board", false, {show, fail, format, file}},
        {"fabrication", "Everything for the manufacturer", false, {folder}},
        {"gerbers", "Gerber files", false, {{"layers", "Layers (empty = all)", K::Text, ""}, folder}},
        {"drill", "Drill files", false, {folder}},
        {"placement", "Placement file", false,
         {{"format", "Written as", K::Choice, "csv", {{"csv", "CSV"}, {"jlcpcb", "As JLCPCB wants it"}, {"pcbway", "As PCBWay wants it"}, {"seeed", "As Seeed Fusion wants it"}, {"nextpcb", "As NextPCB wants it"}, {"elecrow", "As Elecrow wants it"}, {"eurocircuits", "As Eurocircuits wants it"}, {"openpnp", "KiCad .pos, for OpenPnP"}}},
          {"side", "Side", K::Choice, "both", {{"both", "Both sides"}, {"front", "Front"}, {"back", "Back"}}}, variant, file}},
        {"bom", "Bill of materials", false,
         {{"format", "Written as", K::Choice, "csv", {{"csv", "CSV"}, {"xlsx", "Excel workbook"}, {"jlcpcb", "As JLCPCB wants it"}, {"pcbway", "As PCBWay wants it"}, {"seeed", "As Seeed Fusion wants it"}, {"nextpcb", "As NextPCB wants it"}, {"elecrow", "As Elecrow wants it"}, {"eurocircuits", "As Eurocircuits wants it"}, {"order", "A list to order from a supplier"}}}, variant, file}},
        {"ipc2581", "IPC-2581", false, {file}},
        {"odb", "ODB++", false, {file}},
        {"ipcd356", "Netlist for the electrical test (IPC-D-356)", false, {file}},
        {"stackup", "Layer build", false, {file}},
        {"statistics", "Statistics of the board", false, {{"format", "Written as", K::Choice, "text", {{"text", "Text"}, {"json", "JSON"}}}, file}},
        {"step", "3D model (STEP)", false, {{"parts", "With the components", K::Switch, "yes"}, variant, file}},
        {"dxf", "DXF for a mechanical program", false, {file}},
        {"dsn", "Specctra design for an autorouter", false, {file}},
        {"netlist", "Netlist of the schematic", false, {{"format", "Written as", K::Choice, "kicad", {{"kicad", "KiCad"}, {"spice", "SPICE"}}}, file}},
        {"schematic_pdf", "Schematic as PDF", true, {colours, variant, file}},
        {"board_pdf", "Board as PDF", true,
         {{"pages", "Pages: all, assembly-front, assembly-back, or names of layers", K::Text, "all, assembly-front, assembly-back"}, colours,
          {"mirror", "The back as it is seen from the back", K::Switch, "yes"}, variant, file}},
        {"schematic_svg", "Schematic as SVG", false, {variant, file}},
        {"board_svg", "Board as SVG", false, {file}},
        {"picture", "3D picture", false,
         {{"side", "Seen from", K::Choice, "slant", {{"slant", "Above, at an angle"}, {"front", "The front"}, {"back", "The back"}}},
          {"width", "Width in pixels", K::Number, "1600"}, {"height", "Height in pixels", K::Number, "1000"}, variant, file}},
        {"project", "The board file itself", false, {{"beside", "With the files beside it", K::Switch, "no"}, file}},
        {"copy", "Copy files", false, {{"from", "File or folder", K::Text, ""}, {"to", "Into the folder", K::Text, ""}, {"needed", "Fails when there is nothing to copy", K::Switch, "no"}}},
        {"command", "Run a command", false,
         {{"command", "Command", K::Text, ""}, {"any_end", "Whatever it ends with is fine", K::Switch, "no"}, {"keep", "Keep what it writes in a file", K::Switch, "yes"}, file}},
    };
    return kinds;
}

const JobKind* jobKind(const std::string& kind) {
    const auto& kinds = jobKinds();
    const auto found = std::find_if(kinds.begin(), kinds.end(), [&](const JobKind& one) { return kind == one.kind; });
    return found == kinds.end() ? nullptr : &*found;
}

std::string jobOption(const Job& job, const std::string& key) {
    const JobKind* kind = jobKind(job.kind);
    const JobOption* known = nullptr;
    if (kind) for (const JobOption& one : kind->options) if (key == one.key) known = &one;
    const auto said = job.options.find(key);
    if (said == job.options.end()) return known ? known->usual : std::string();
    // A choice nobody knows is as if nothing was said.
    if (known && known->kind == JobOption::Kind::Choice && std::none_of(known->choices.begin(), known->choices.end(), [&](const auto& one) { return said->second == one.first; })) return known->usual;
    return said->second;
}

bool jobSwitch(const Job& job, const std::string& key) { return jobOption(job, key) == "yes"; }

std::string freshJobId(const JobSet& set) {
    for (int n = 1;; ++n) {
        const std::string id = std::to_string(n);
        const auto has = [&](const auto& list) { return std::any_of(list.begin(), list.end(), [&](const auto& one) { return one.id == id; }); };
        if (!has(set.jobs) && !has(set.outputs)) return id;
    }
}

std::vector<const Job*> jobsOf(const JobSet& set, const JobOutput& output) {
    std::vector<const Job*> list;
    if (output.jobs.empty()) {
        for (const Job& job : set.jobs) list.push_back(&job);
        return list;
    }
    for (const std::string& id : output.jobs) {
        const auto found = std::find_if(set.jobs.begin(), set.jobs.end(), [&](const Job& job) { return job.id == id; });
        if (found != set.jobs.end()) list.push_back(&*found);
    }
    return list;
}

JobSet usualJobs() {
    JobSet set;
    for (const char* kind : {"check_schematic", "check_board", "gerbers", "drill", "ipcd356", "bom", "placement", "schematic_pdf", "board_pdf", "step"}) {
        set.jobs.push_back({freshJobId(set), kind, {}, {}});
    }
    // Warnings are told, and do not stop the files.
    set.jobs[0].options["show"] = set.jobs[1].options["show"] = "errors";
    set.outputs.push_back({freshJobId(set), "For the manufacturer", true, "output/${PROJECTNAME}-fabrication.zip", {"1", "2", "3", "4", "5", "6", "7"}});
    set.outputs.push_back({freshJobId(set), "Documents", false, "output/documents", {"8", "9", "10"}});
    return set;
}

}  // namespace ctrleda::core
