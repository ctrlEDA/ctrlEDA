// Jobs: what is written and checked for a board, one after the other, into a folder or a ZIP file.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ctrleda/core/Jobs.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Jobs.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/Outputs.h"
#include "ctrleda/jobs/Run.h"
#include "ctrleda/step/Step.h"

using namespace ctrleda;
using namespace ctrleda::core;
namespace fs = std::filesystem;

namespace {

struct Place {
    fs::path path;
    explicit Place(const std::string& name) : path(fs::temp_directory_path() / ("ctrleda-" + name)) { fs::remove_all(path); fs::create_directories(path); }
    ~Place() { fs::remove_all(path); }
    std::string read(const std::string& file) const {
        std::ifstream in(path / file, std::ios::binary);
        std::ostringstream all;
        all << in.rdbuf();
        return all.str();
    }
};

Board small() {
    Board board;
    board.name = "small", board.copperLayers = 2;
    board.outline = {{0, 0}, {fromMm(40), 0}, {fromMm(40), fromMm(20)}, {0, fromMm(20)}};
    const int a = board.addNet("A");
    for (int i = 0; i < 2; ++i) {
        Footprint one;
        one.reference = "R" + std::to_string(i + 1), one.name = "R_0603", one.value = "10k", one.position = {fromMm(10.0 + 20 * i), fromMm(10)};
        Pad pad;
        pad.name = "1", pad.width = pad.height = fromMm(1), pad.net = a;
        one.pads.push_back(pad);
        board.footprints.push_back(one);
    }
    Track track;
    track.net = a, track.a = {fromMm(10), fromMm(10)}, track.b = {fromMm(30), fromMm(10)}, track.width = fromMm(0.3);
    board.tracks.push_back(track);
    Via via;
    via.net = a, via.position = {fromMm(20), fromMm(10)}, via.diameter = fromMm(0.8), via.drill = fromMm(0.4);
    board.vias.push_back(via);
    board.variants.push_back({"light", {"R2"}, {}, {}});
    return board;
}

}  // namespace

TEST_CASE("An output runs its jobs and puts their files into a ZIP or a folder", "[jobs]") {
    const Place place("jobs");
    Board board = small();
    board.jobs.jobs = {{"g", "gerbers", {}, {{"layers", "F.Cu, Edge.Cuts"}, {"folder", "gerber/"}}}, {"d", "drill", {}, {}}, {"b", "bom", {}, {{"variant", "light"}, {"file", "lists/${PROJECTNAME}-${VARIANT}"}}},
                       {"s", "statistics", {}, {{"format", "json"}}}};
    board.jobs.outputs = {{"z", "", true, "out/${PROJECTNAME}", {"g", "d"}}, {"f", "", false, "out/papers", {"s", "b"}}, {"all", "", false, "out/all", {}}};
    jobs::Around around;
    around.boardFile = place.path / "my board.ctrlboard";
    const jobs::OutputResult zip = jobs::run(board, board.jobs, board.jobs.outputs[0], around);
    CHECK(zip.good);
    const auto packed = io::readZipArchive(place.read("out/my_board.zip"));
    CHECK(packed.count("gerber/my_board-F_Cu.gbr") == 1);
    CHECK(packed.count("gerber/my_board-Edge_Cuts.gbr") == 1);
    CHECK(packed.count("gerber/my_board-B_Cu.gbr") == 0);
    CHECK(packed.count("my_board-PTH.drl") == 1);
    const jobs::OutputResult papers = jobs::run(board, board.jobs, board.jobs.outputs[1], around);
    CHECK(papers.good);
    REQUIRE(papers.jobs.size() == 2);
    CHECK(papers.jobs[0].id == "s");   // in the order the output says
    const std::string list = place.read("out/papers/lists/my_board-light.csv");
    CHECK(list.find("R1") != std::string::npos);
    CHECK(place.read("out/papers/my_board-statistics.json").find("\"width_mm\": 40.0") != std::string::npos);
    CHECK(jobs::run(board, board.jobs, board.jobs.outputs[2], around).jobs.size() == 4);
    // The jobs stay with the board, and in a file of their own.
    CHECK(io::readBoard(io::writeBoard(board)).jobs == board.jobs);
    CHECK(io::readJobs(io::writeJobs(board.jobs)) == board.jobs);
}

TEST_CASE("A check that finds something fails and the files are written, a job that cannot do its work stops them", "[jobs]") {
    const Place place("jobs-fail");
    Board board = small();
    board.tracks.clear(), board.vias.clear();   // a connection is missing now
    jobs::Around around;
    around.boardFile = place.path / "b.ctrlboard";
    JobSet set;
    set.jobs = {{"1", "check_board", {}, {{"show", "errors"}}}, {"2", "bom", {}, {}}};
    JobOutput to{"o", "", false, "out", {}};
    jobs::OutputResult result = jobs::run(board, set, to, around);
    CHECK_FALSE(result.good);
    CHECK(result.written);
    CHECK_FALSE(result.jobs[0].good);
    CHECK(result.jobs[1].good);
    CHECK(place.read("out/b-board-check.txt").find("error") != std::string::npos);
    set.jobs[0].options["fail"] = "no";
    CHECK(jobs::run(board, set, to, around).good);
    fs::remove_all(place.path / "out");
    // The board has no such layer: nothing of the output is written.
    set.jobs.push_back({"3", "gerbers", {}, {{"layers", "In5.Cu"}}});
    result = jobs::run(board, set, to, around);
    CHECK_FALSE(result.written);
    CHECK_FALSE(fs::exists(place.path / "out"));
    around.stopAtFailure = true;
    std::rotate(set.jobs.begin(), set.jobs.begin() + 2, set.jobs.end());
    CHECK(jobs::run(board, set, to, around).jobs.size() == 1);
    // Names that lead out of the output, kinds nobody knows, drawings without a window.
    jobs::Files files;
    CHECK_FALSE(jobs::runJob(board, {"x", "bom", {}, {{"file", "../../bom.csv"}}}, around, files).good);
    CHECK_FALSE(jobs::runJob(board, {"x", "bom", {}, {{"file", "/tmp/bom.csv"}}}, around, files).good);
    CHECK_FALSE(jobs::runJob(board, {"x", "pcb_export_gencad", {}, {}}, around, files).good);
    CHECK_FALSE(jobs::runJob(board, {"x", "board_pdf", {}, {}}, around, files).good);
    CHECK_FALSE(jobs::runJob(board, {"x", "bom", {}, {{"variant", "none"}}}, around, files).good);
    CHECK(files.empty());
}

#ifndef _WIN32
TEST_CASE("Commands run only where they are allowed, and see what was written before them", "[jobs]") {
    const Place place("jobs-command");
    const Board board = small();
    std::ofstream(place.path / "read me.txt") << "hello";
    jobs::Around around;
    around.boardFile = place.path / "b.ctrlboard";
    JobSet set;
    set.jobs = {{"1", "bom", {}, {}}, {"2", "copy", {}, {{"from", "read me.txt"}, {"to", "notes"}}},
                {"3", "command", {}, {{"command", "wc -l < \"$CTRLEDA_OUTPUT/${PROJECTNAME}-bom.csv\" > \"$CTRLEDA_OUTPUT/lines.txt\"; pwd; exit 3"}}}};
    const JobOutput to{"o", "", false, "out", {}};
    CHECK_FALSE(jobs::run(board, set, to, around).written);
    around.commands = true;
    jobs::OutputResult result = jobs::run(board, set, to, around);
    CHECK(result.written);
    CHECK_FALSE(result.good);
    CHECK(result.jobs[2].message.find("3") != std::string::npos);
    CHECK(std::stoi(place.read("out/lines.txt")) >= 2);
    CHECK(place.read("out/notes/read me.txt") == "hello");
    CHECK(place.read("out/b-command-3.log").find("jobs-command") != std::string::npos);
    set.jobs[2].options["any_end"] = "yes";
    CHECK(jobs::run(board, set, to, around).good);
    // Out of the folder of the board only with commands allowed.
    around.commands = false;
    jobs::Files files;
    CHECK_FALSE(jobs::runJob(board, {"c", "copy", {}, {{"from", "/etc/hostname"}}}, around, files).good);
}
#endif

TEST_CASE("Every kind of job that needs no window writes something for a board", "[jobs]") {
    const Place place("jobs-kinds");
    Board board = small();
    SchSymbol part;
    part.reference = "R1", part.value = "10k", part.footprint = "R_0603";
    part.symbol.name = "R", part.symbol.pins.push_back({});
    part.symbol.pins[0].number = "1";
    board.schematic.symbols.push_back(part);
    jobs::Around around;
    around.boardFile = place.path / "b.ctrlboard";
    for (const JobKind& kind : jobKinds()) {
        const std::string name = kind.kind;
        if (kind.painted || name == "command" || name == "copy" || (name == "step" && !step::available())) continue;
        INFO(name);
        jobs::Files files;
        const jobs::JobResult result = jobs::runJob(board, {"1", name, {}, {{"fail", "no"}}}, around, files);
        INFO(result.message);
        CHECK(result.good);
        CHECK_FALSE(files.empty());
        for (const auto& [file, content] : files) CHECK_FALSE(content.empty());
        // What is usual for an option is one of its choices.
        for (const JobOption& option : kind.options) if (option.kind == JobOption::Kind::Choice) CHECK(std::any_of(option.choices.begin(), option.choices.end(), [&](const auto& one) { return std::string(one.first) == option.usual; }));
    }
    for (const Job& job : usualJobs().jobs) CHECK(jobKind(job.kind));
}

TEST_CASE("A netlist is written so that it is read back", "[jobs][io]") {
    io::Netlist netlist;
    netlist.components.push_back({"R1", "10 \"k\"", "R_0603", true, {{"mpn", "ABC\\1"}}, {}});
    netlist.nets.push_back({"/A", {{"R1", "1"}, {"U1", "3"}}, {}});
    const io::Netlist back = io::readKicadNetlist(io::writeKicadNetlist(netlist));
    REQUIRE(back.components.size() == 1);
    CHECK(back.components[0].reference == "R1");
    CHECK(back.components[0].value == "10 \"k\"");
    CHECK(back.components[0].doNotPlace);
    CHECK(back.components[0].fields.at("mpn") == "ABC\\1");
    REQUIRE(back.nets.size() == 1);
    CHECK(back.nets[0].pins == netlist.nets[0].pins);
}

TEST_CASE("A set of jobs of KiCad comes over with the project", "[jobs][kicad]") {
    const Place place("jobs-kicad");
    std::ofstream(place.path / "p.kicad_pcb") << R"((kicad_pcb (version 20240108) (net 0 "") (gr_rect (start 0 0) (end 20 20) (layer "Edge.Cuts"))))";
    std::ofstream(place.path / "p.kicad_jobset") << R"({"jobs": [
      {"id": "a1", "type": "pcb_drc", "description": "Rules", "settings": {"severity": 32, "fail_on_error": false, "format": "json", "output_filename": "drc.json"}},
      {"id": "a2", "type": "pcb_export_gerbers", "description": "", "settings": {"layers": ["F.Cu", "B.Cu", "F.SilkS"], "output_filename": "gerber/"}},
      {"id": "a3", "type": "pcb_export_gencad", "description": "", "settings": {"output_filename": "x.cad", "use_unique_pins": true}},
      {"id": "a4", "type": "special_execute", "description": "", "settings": {"command": "make", "ignore_exit_code": true}},
      {"id": "a5", "type": "pcb_export_3d", "description": "", "settings": {"format": "glb"}}],
      "meta": {"version": 1}, "outputs": [{"id": "o1", "type": "archive", "description": "Zip", "only": ["a2", "a1"], "settings": {"output_path": "out.zip", "format": "zip"}},
      {"type": "folder", "settings": {"output_path": "output/"}}]})";
    io::KicadProjectReport report;
    const Board board = io::importKicadProject((place.path / "p.kicad_pcb").string(), &report);
    REQUIRE(board.jobs.jobs.size() == 5);
    const auto& jobs = board.jobs.jobs;
    CHECK(jobs[0].kind == "check_board");
    CHECK(jobs[0].name == "Rules");
    CHECK(jobOption(jobs[0], "show") == "errors");
    CHECK_FALSE(jobSwitch(jobs[0], "fail"));
    CHECK(jobOption(jobs[0], "file") == "drc.json");
    CHECK(jobOption(jobs[1], "layers") == "F.Cu, B.Cu, F.SilkS");
    CHECK(jobOption(jobs[1], "folder") == "gerber/");
    CHECK(jobs[2].kind == "pcb_export_gencad");   // kept as it is
    CHECK(jobs[2].options.at("use_unique_pins") == "true");
    CHECK(jobs[3].kind == "command");
    CHECK(jobSwitch(jobs[3], "any_end"));
    CHECK(jobs[4].kind == "pcb_export_3d");
    REQUIRE(board.jobs.outputs.size() == 2);
    CHECK(board.jobs.outputs[0].archive);
    CHECK(board.jobs.outputs[0].jobs == std::vector<std::string>{"a2", "a1"});
    CHECK_FALSE(board.jobs.outputs[1].id.empty());
    CHECK(std::count_if(report.notes.begin(), report.notes.end(), [](const std::string& note) { return note.find("Job ") == 0; }) == 2);
    CHECK_THROWS(io::readJobs("{}"));
    CHECK_THROWS(io::readJobs("not json"));
}
