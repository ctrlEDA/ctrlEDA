#include "ctrleda/io/Jobs.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

#include "JobsJson.h"

namespace ctrleda::io {

using nlohmann::json;
using core::Job;
using core::JobOutput;
using core::JobSet;

namespace {

std::string textAt(const json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); }

// Ids that are missing or used twice become new ones.
void giveIds(JobSet& set) {
    std::set<std::string> seen;
    const auto each = [&](auto& list) {
        for (auto& one : list) {
            if (!one.id.empty() && seen.insert(one.id).second) continue;
            one.id.clear();
            one.id = core::freshJobId(set);
            seen.insert(one.id);
        }
    };
    each(set.jobs), each(set.outputs);
}

// KiCad's name of a job, and ours.
const std::map<std::string, const char*>& kicadKinds() {
    static const std::map<std::string, const char*> kinds{
        {"pcb_drc", "check_board"}, {"sch_erc", "check_schematic"}, {"pcb_export_gerbers", "gerbers"}, {"pcb_export_gerber", "gerbers"}, {"pcb_export_drill", "drill"},
        {"pcb_export_pos", "placement"}, {"sch_export_bom", "bom"}, {"sch_export_pythonbom", "bom"}, {"pcb_export_ipc2581", "ipc2581"}, {"pcb_export_odb", "odb"},
        {"pcb_export_ipcd356", "ipcd356"}, {"pcb_export_stackup", "stackup"}, {"pcb_export_stats", "statistics"}, {"pcb_export_3d", "step"}, {"pcb_export_dxf", "dxf"},
        {"pcb_export_specctra_dsn", "dsn"}, {"sch_export_netlist", "netlist"}, {"sch_export_plot_pdf", "schematic_pdf"}, {"pcb_export_pdf", "board_pdf"},
        {"sch_export_plot_svg", "schematic_svg"}, {"pcb_export_svg", "board_svg"}, {"pcb_render", "picture"}, {"special_archive", "project"},
        {"special_copyfiles", "copy"}, {"special_execute", "command"}};
    return kinds;
}

Job kicadJob(const json& entry, std::vector<std::string>* notes) {
    Job job;
    job.id = textAt(entry, "id"), job.name = textAt(entry, "description");
    const std::string type = textAt(entry, "type");
    const json settings = entry.contains("settings") && entry["settings"].is_object() ? entry["settings"] : json::object();
    const auto of = [&](const char* key) { return textAt(settings, key); };
    const auto on = [&](const char* key, bool usual) { return settings.contains(key) && settings[key].is_boolean() ? settings[key].get<bool>() : usual; };
    const auto note = [&](const std::string& words) { if (notes) notes->push_back("Job " + (job.name.empty() ? type : job.name) + ": " + words); };
    const auto known = kicadKinds().find(type);
    std::string format = of("format");
    bool ours = known != kicadKinds().end();
    if (type == "pcb_export_3d" && !format.empty() && format != "step") ours = false, note("models are written as STEP here, not as " + format);
    if (!ours) {
        job.kind = type;
        for (const auto& [key, value] : settings.items()) if (!value.is_structured() && !value.is_null()) job.options[key] = value.is_string() ? value.get<std::string>() : value.dump();
        if (type != "pcb_export_3d") note("it is kept, but nothing here does " + type);
        return job;
    }
    job.kind = known->second;
    // The file it writes; a folder it names goes before the name.
    std::string file = of("output_filename");
    if (file.empty()) file = of("output_dir");
    std::replace(file.begin(), file.end(), '\\', '/');
    for (const core::JobOption& option : core::jobKind(job.kind)->options) if (!file.empty() && (std::string(option.key) == "file" || std::string(option.key) == "folder")) job.options[option.key] = file;
    std::string variant = of("variant");
    if (variant.empty()) variant = of("variant_name");
    if (variant.empty() && settings.contains("variant_names") && settings["variant_names"].is_array() && !settings["variant_names"].empty() && settings["variant_names"][0].is_string()) {
        variant = settings["variant_names"][0].get<std::string>();
        if (settings["variant_names"].size() > 1) note("only the first of its variants came over");
    }
    if (!variant.empty()) job.options["variant"] = variant;
    if (job.kind == "check_board" || job.kind == "check_schematic") {
        // 32 stands for errors and 16 for warnings.
        const int weights = settings.contains("severity") && settings["severity"].is_number_integer() ? settings["severity"].get<int>() : 48;
        if ((weights & 48) == 32) job.options["show"] = "errors";
        if ((weights & 48) == 16) job.options["show"] = "warnings";
        if (!on("fail_on_error", true)) job.options["fail"] = "no";
        if (format == "json") job.options["format"] = "json";
    } else if (job.kind == "gerbers") {
        std::string layers;
        if (settings.contains("layers") && settings["layers"].is_array()) for (const json& layer : settings["layers"]) if (layer.is_string()) layers += (layers.empty() ? "" : ", ") + layer.get<std::string>();
        if (!layers.empty()) job.options["layers"] = layers;
    } else if (job.kind == "placement") {
        if (format == "ascii") job.options["format"] = "openpnp";
        if (format == "gerber") note("positions are written as CSV here, not as a Gerber file");
        if (const std::string side = of("side"); side == "front" || side == "back") job.options["side"] = side;
    } else if (job.kind == "statistics") {
        if (of("output_format") == "json") job.options["format"] = "json";
    } else if (job.kind == "step") {
        if (on("board_only", false) || !on("export_components", true)) job.options["parts"] = "no";
    } else if (job.kind == "netlist") {
        if (format == "spice" || format == "spicemodel") job.options["format"] = "spice";
        else if (!format.empty() && format != "kicad" && format != "kicadsexpr") note("the netlist is written in KiCad's form, not as " + format);
    } else if (job.kind == "schematic_pdf" || job.kind == "board_pdf") {
        if (on("black_and_white", false)) job.options["colours"] = "black";
        if (job.kind == "board_pdf") {
            std::string pages;
            for (const char* list : {"layers", "plot_layer_sequence"}) if (pages.empty() && settings.contains(list) && settings[list].is_array()) for (const json& layer : settings[list]) if (layer.is_string()) pages += (pages.empty() ? "" : ", ") + layer.get<std::string>();
            if (!pages.empty()) job.options["pages"] = pages;
            if (!on("mirror", false)) job.options["mirror"] = "no";
        }
    } else if (job.kind == "picture") {
        const std::string side = of("side");
        job.options["side"] = side == "bottom" ? "back" : "front";
        for (const char* size : {"width", "height"}) if (settings.contains(size) && settings[size].is_number()) job.options[size] = std::to_string(settings[size].get<int>());
        if (!format.empty() && format != "png") note("the picture is written as PNG, not as " + format);
        if (side == "left" || side == "right" || side == "front" || side == "back") note("the picture is seen from above here"), job.options["side"] = "slant";
    } else if (job.kind == "project") {
        if (on("include_extra_files", false)) job.options["beside"] = "yes";
    } else if (job.kind == "copy") {
        if (const std::string from = of("source"); !from.empty()) job.options["from"] = from;
        if (const std::string to = of("dest"); !to.empty()) job.options["to"] = to;
        if (on("zero_copies_error", false)) job.options["needed"] = "yes";
    } else if (job.kind == "command") {
        job.options["command"] = of("command");
        if (on("ignore_exit_code", false)) job.options["any_end"] = "yes";
        if (!on("record_output", true)) job.options["keep"] = "no";
    }
    return job;
}

JobSet kicadJobs(const json& j, std::vector<std::string>* notes) {
    JobSet set;
    for (const json& entry : j.value("jobs", json::array())) if (entry.is_object() && !textAt(entry, "type").empty()) set.jobs.push_back(kicadJob(entry, notes));
    for (const json& entry : j.value("outputs", json::array())) {
        if (!entry.is_object()) continue;
        JobOutput output;
        output.id = textAt(entry, "id"), output.name = textAt(entry, "description"), output.archive = textAt(entry, "type") == "archive";
        if (entry.contains("settings")) output.path = textAt(entry["settings"], "output_path");
        std::replace(output.path.begin(), output.path.end(), '\\', '/');
        if (entry.contains("only") && entry["only"].is_array()) for (const json& id : entry["only"]) if (id.is_string()) output.jobs.push_back(id.get<std::string>());
        set.outputs.push_back(std::move(output));
    }
    return set;
}

}  // namespace

json jobsJson(const JobSet& set) {
    json j = {{"jobs", json::array()}, {"outputs", json::array()}};
    for (const Job& job : set.jobs) {
        json entry = {{"id", job.id}, {"kind", job.kind}};
        if (!job.name.empty()) entry["name"] = job.name;
        if (!job.options.empty()) entry["options"] = job.options;
        j["jobs"].push_back(entry);
    }
    for (const JobOutput& output : set.outputs) {
        json entry = {{"id", output.id}, {"to", output.archive ? "zip" : "folder"}, {"path", output.path}};
        if (!output.name.empty()) entry["name"] = output.name;
        if (!output.jobs.empty()) entry["jobs"] = output.jobs;
        j["outputs"].push_back(entry);
    }
    return j;
}

JobSet jobsFrom(const json& j) {
    JobSet set;
    if (!j.is_object()) return set;
    for (const json& entry : j.value("jobs", json::array())) {
        if (!entry.is_object() || textAt(entry, "kind").empty()) continue;
        Job job{textAt(entry, "id"), textAt(entry, "kind"), textAt(entry, "name"), {}};
        if (entry.contains("options") && entry["options"].is_object()) for (const auto& [key, value] : entry["options"].items()) if (value.is_string()) job.options[key] = value.get<std::string>();
        set.jobs.push_back(std::move(job));
    }
    for (const json& entry : j.value("outputs", json::array())) {
        if (!entry.is_object()) continue;
        JobOutput output{textAt(entry, "id"), textAt(entry, "name"), textAt(entry, "to") == "zip", textAt(entry, "path"), {}};
        if (entry.contains("jobs") && entry["jobs"].is_array()) for (const json& id : entry["jobs"]) if (id.is_string()) output.jobs.push_back(id.get<std::string>());
        set.outputs.push_back(std::move(output));
    }
    giveIds(set);
    return set;
}

std::string writeJobs(const JobSet& set) {
    json j = jobsJson(set);
    j["format"] = "ctrlEDA jobs";
    return j.dump(2) + "\n";
}

JobSet readJobs(const std::string& text, std::vector<std::string>* notes) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("jobs") || !j["jobs"].is_array()) throw std::runtime_error("This file has no jobs in it");
    if (j.contains("format")) return jobsFrom(j);
    JobSet set = kicadJobs(j, notes);
    giveIds(set);
    return set;
}

}  // namespace ctrleda::io
