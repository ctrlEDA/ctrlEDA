// Chains of nets through parts in series, and tuning profiles.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include "ctrleda/core/CustomRules.h"
#include "ctrleda/core/Length.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadImport.h"

using namespace ctrleda;
using namespace ctrleda::core;
using Catch::Matchers::WithinAbs;

namespace {

int found(const Board& board, const std::string& type) {
    const auto report = drc::check(board);
    return static_cast<int>(std::count_if(report.violations.begin(), report.violations.end(), [&](const auto& one) { return one.type == type; }));
}

void part(Board& board, const std::string& reference, double x, double y, std::vector<int> nets) {
    Footprint one;
    one.reference = reference, one.name = "x", one.position = {fromMm(x), fromMm(y)};
    for (std::size_t i = 0; i < nets.size(); ++i) {
        Pad pad;
        pad.name = std::to_string(i + 1), pad.shape = PadShape::Circle, pad.width = pad.height = fromMm(0.6), pad.offset = {fromMm(2.0 * static_cast<double>(i)), 0}, pad.net = nets[i];
        one.pads.push_back(pad);
    }
    board.footprints.push_back(one);
}

void track(Board& board, int net, double x1, double y1, double x2, double y2, int layer = 0) {
    Track one;
    one.net = net, one.layer = layer, one.a = {fromMm(x1), fromMm(y1)}, one.b = {fromMm(x2), fromMm(y2)}, one.width = fromMm(0.2);
    board.tracks.push_back(one);
}

// U1.1 -- 10 mm -- R1 (2 mm between its pads) -- 20 mm -- U2.1
Board line() {
    Board board;
    board.name = "line";
    board.copperLayers = 2;
    board.outline = {{0, 0}, {fromMm(60), 0}, {fromMm(60), fromMm(30)}, {0, fromMm(30)}};
    const int a = board.addNet("A"), b = board.addNet("B");
    part(board, "U1", 5, 10, {a}), part(board, "R1", 15, 10, {a, b}), part(board, "U2", 37, 10, {b});
    track(board, a, 5, 10, 15, 10), track(board, b, 17, 10, 37, 10);
    board.rules.netChains = {{"SIG", "fast", {}, {"A", "B"}, "U1.1", "U2.1"}};
    return board;
}

}  // namespace

TEST_CASE("A chain runs from pad to pad through the parts in series", "[chains]") {
    Board board = line();
    const ChainPath path = chainPath(board, board.rules.netChains[0]);
    CHECK(path.status == ChainPath::Status::Through);
    CHECK_THAT(path.length, WithinAbs(32e6, 1));
    CHECK(path.stubs.empty());
    const double per = delayPerMm(board, 0, fromMm(0.2));
    CHECK_THAT(path.delay, WithinAbs(32 * per, 1e-6));
    CHECK(io::readBoard(io::writeBoard(board)).rules.netChains == board.rules.netChains);

    // A branch from the middle of a track, with a bend and through a via, is not of the way.
    track(board, 2, 27, 10, 27, 14), track(board, 2, 27, 14, 30, 14);
    Via via;
    via.net = 2, via.position = {fromMm(30), fromMm(14)}, via.diameter = fromMm(0.6), via.drill = fromMm(0.3);
    board.vias.push_back(via);
    track(board, 2, 30, 14, 30, 19, 1);
    const ChainPath branched = chainPath(board, board.rules.netChains[0]);
    CHECK(branched.status == ChainPath::Status::Through);
    CHECK_THAT(branched.length, WithinAbs(32e6, 1));
    REQUIRE(branched.stubs.size() == 1);
    CHECK_THAT(branched.stubs[0].length, WithinAbs(12e6, 1));
    CHECK(branched.stubs[0].at == Point{fromMm(27), fromMm(10)});
    CHECK(branched.stubs[0].delay > 12 * per * 0.9);

    // Without ends all of it counts; so it does where the copper goes round in a ring, or is not laid yet.
    board.rules.netChains[0].to = "";
    CHECK(chainPath(board, board.rules.netChains[0]).status == ChainPath::Status::NoEnds);
    CHECK_THAT(chainPath(board, board.rules.netChains[0]).length, WithinAbs(44e6, 1));
    board.rules.netChains[0].to = "U2.1";
    track(board, 2, 27, 14, 37, 10);
    CHECK(chainPath(board, board.rules.netChains[0]).status == ChainPath::Status::Loop);
    board.tracks.erase(board.tracks.begin());
    board.tracks.pop_back();
    CHECK(chainPath(board, board.rules.netChains[0]).status == ChainPath::Status::Open);
}

TEST_CASE("Rules hold a chain to a length, its branches short and copper under it", "[chains]") {
    Board board = line();
    track(board, 2, 27, 10, 27, 15);
    RuleItem item;
    item.kind = RuleItem::Kind::Track, item.index = 0, item.net = 1;
    CHECK(CustomRules::holds(board, "A.inNetChain('SIG') && A.hasNetChain() && A.inNetChainClass('fast')", item));
    CHECK_FALSE(CustomRules::holds(board, "A.inNetChain('OTHER')", item));
    const auto rule = [&](const std::string& constraint) { setCustomRules(board.rules, "(rule \"r\" (condition \"A.inNetChain('SIG')\") (constraint " + constraint + "))"); };
    rule("net_chain_length (max 33mm)");
    CHECK(found(board, "chain_length") == 0);
    rule("net_chain_length (max 31mm)");
    CHECK(found(board, "chain_length") == 1);
    rule("net_chain_length (min 1ps) (max 10ps)");
    CHECK(found(board, "chain_length") == 1);
    rule("stub_length (max 6mm)");
    CHECK(found(board, "chain_stub") == 0);
    rule("stub_length (max 4mm)");
    CHECK(found(board, "chain_stub") == 1);

    rule("return_path (layer \"B.Cu\") (net \"GND\")");
    CHECK(customRuleText(CustomRules(board.rules.customRules).rules()[0]).find("(return_path (layer \"B.Cu\") (net \"GND\"))") == std::string::npos);
    CHECK(customRuleText(CustomRules(board.rules.customRules).rules()[0]).find("return_path (layer \"B.Cu\") (net \"GND\")") != std::string::npos);
    CHECK(found(board, "chain_return_path") == 2);   // nothing is under either of its nets
    Zone ground;
    ground.net = board.addNet("GND"), ground.layer = 1, ground.keepIslands = true;
    ground.outline = {{fromMm(1), fromMm(1)}, {fromMm(30), fromMm(1)}, {fromMm(30), fromMm(29)}, {fromMm(1), fromMm(29)}};
    board.zones.push_back(ground);
    fillZones(board);
    CHECK(found(board, "chain_return_path") == 1);   // the end of the second net sticks out
    board.zones[0].outline[1].x = board.zones[0].outline[2].x = fromMm(59);
    fillZones(board);
    CHECK(found(board, "chain_return_path") == 0);
    rule("return_path (layer \"B.Cu\") (net \"PWR\")");
    CHECK(found(board, "chain_return_path") == 2);   // copper, but of another net
    CHECK_THROWS(CustomRules("(rule \"r\" (constraint return_path (net \"GND\")))"));
}

TEST_CASE("Signals through parts in series are offered as chains", "[chains]") {
    Board board = line();
    CHECK(possibleChains(board).empty());   // it is in one
    board.rules.netChains.clear();
    const std::vector<NetChain> offered = possibleChains(board);
    REQUIRE(offered.size() == 1);
    CHECK(offered[0].nets == std::vector<std::string>{"A", "B"});
    CHECK(offered[0].from == "U1.1");
    CHECK(offered[0].to == "U2.1");
}

TEST_CASE("A tuning profile says how wide tracks are and how fast signals run", "[chains]") {
    Board board = line();
    TuningProfile profile;
    profile.name = "FAST", profile.impedance = 50, profile.layers = {{0, fromMm(0.31), fromMm(0.17), 5.0}}, profile.viaDelay = 7, profile.vias = {{0, 1, 12.5}}, profile.bridgeDelay = 3;
    board.rules.tuningProfiles = {profile};
    NetClass netClass;
    netClass.name = "SPEED", netClass.tuningProfile = "FAST", netClass.trackWidth = fromMm(0.2);
    board.rules.classes = {netClass};
    CHECK(board.tuningProfileOf(1) == nullptr);
    board.rules.netChains[0].netClass = "SPEED";   // the chain gives its nets the class
    REQUIRE(board.tuningProfileOf(1) != nullptr);
    CHECK(board.trackWidthOn(1, 0) == fromMm(0.31));
    CHECK(board.trackWidthOn(1, 1) == fromMm(0.2));
    CHECK(pairGapOn(board, 1, 2, 0, fromMm(0.31)) == fromMm(0.17));
    CHECK_THAT(netDelay(board, 1), WithinAbs(50, 1e-6));
    CHECK_THAT(chainPath(board, board.rules.netChains[0]).delay, WithinAbs(30 * 5 + 2 * 3, 1e-6));
    Via via;
    via.net = 2, via.position = {fromMm(27), fromMm(10)}, via.diameter = fromMm(0.6), via.drill = fromMm(0.3);
    const double before = netDelay(board, 2);
    board.vias.push_back(via);
    track(board, 2, 27, 10, 27, 11, 1);
    CHECK_THAT(netDelay(board, 2) - before, WithinAbs(12.5 + delayPerMm(board, 1, fromMm(0.2)), 1e-6));
    CHECK(io::readBoard(io::writeBoard(board)).rules.tuningProfiles == board.rules.tuningProfiles);
    CHECK(io::readBoard(io::writeBoard(board)).rules.classes == board.rules.classes);

    CHECK(found(board, "tuning_profile_width") == 0);   // off unless asked
    board.rules.severity["tuning_profile_width"] = Severity::Warning;
    CHECK(found(board, "tuning_profile_width") == 2);
    CHECK(found(board, "tuning_profile_missing") == 0);
    board.rules.classes[0].tuningProfile = "GONE";
    CHECK(found(board, "tuning_profile_missing") == 1);
    CHECK(found(board, "chain_profiles") == 0);
    board.nets[1].netClass = "OTHER";
    NetClass other;
    other.name = "OTHER";
    board.rules.classes.push_back(other);
    CHECK(found(board, "chain_profiles") == 1);
}

TEST_CASE("Chains, tuning profiles and lengths in the package come over from KiCad", "[chains][kicad]") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "ctrleda-chains";
    fs::create_directories(folder);
    // The second part is placed the way KiCad 11 writes it.
    std::ofstream(folder / "c.kicad_pcb") << R"((kicad_pcb (version 20260301) (generator "pcbnew") (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
  (gr_rect (start 0 0) (end 60 30) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
  (footprint "one" (layer "F.Cu") (at 5 10) (property "Reference" "U1" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "A") (die_length 2.5) (die_delay 17) (uuid "aaaaaaaa-0000-4000-8000-000000000001")))
  (footprint "two" (layer "F.Cu") (transform (translate 15 10) (rotate 90)) (property "Reference" "R1" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "A") (uuid "aaaaaaaa-0000-4000-8000-000000000002"))
    (pad "2" smd rect (at 2 0) (size 1 1) (layers "F.Cu") (net "B") (uuid "aaaaaaaa-0000-4000-8000-000000000003")))
  (footprint "one" (layer "F.Cu") (at 35 8) (property "Reference" "U2" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "B") (uuid "aaaaaaaa-0000-4000-8000-000000000004")))
  (segment (start 5 10) (end 15 10) (width 0.3) (layer "F.Cu") (net "A"))
  (segment (start 15 8) (end 35 8) (width 0.3) (layer "F.Cu") (net "B"))
  (net_chains (net_chain (name "SIG") (members (net "A") (net "B")) (terminal_pad "aaaaaaaa-0000-4000-8000-000000000001") (terminal_pad "aaaaaaaa-0000-4000-8000-000000000004")))))";
    std::ofstream(folder / "c.kicad_pro") << R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2, "track_width": 0.2}, {"name": "FAST", "tuning_profile": "P50"}],
      "netclass_patterns": [{"netclass": "FAST", "pattern": "A"}]},
      "tuning_profiles": {"meta": {"version": 2}, "tuning_profiles_impedance_geometric": [{"profile_name": "P50", "type": 0, "target_impedance": 50.0, "enable_time_domain_tuning": true,
        "layer_entries": [{"signal_layer": "F.Cu", "width": 300000, "diff_pair_gap": 0, "delay": 6000000}], "via_overrides": [], "via_prop_delay": 0}]}})";
    const Board board = io::importKicadProject((folder / "c.kicad_pro").string());
    REQUIRE(board.footprints.size() == 3);
    CHECK(board.footprints[1].position.x - board.footprints[0].position.x == fromMm(10));
    CHECK(board.footprints[0].pads[0].dieLength == fromMm(2.5));
    CHECK_THAT(board.footprints[0].pads[0].dieDelay, WithinAbs(17, 1e-9));
    REQUIRE(board.rules.netChains.size() == 1);
    const NetChain& chain = board.rules.netChains[0];
    CHECK(chain.name == "SIG");
    CHECK(chain.nets.size() == 2);
    CHECK(((chain.from == "U1.1" && chain.to == "U2.1") || (chain.from == "U2.1" && chain.to == "U1.1")));
    const ChainPath path = chainPath(board, chain);
    CHECK(path.status == ChainPath::Status::Through);
    REQUIRE(board.rules.tuningProfiles.size() == 1);
    const TuningProfile& profile = board.rules.tuningProfiles[0];
    CHECK(profile.name == "P50");
    CHECK_THAT(profile.impedance, WithinAbs(50, 1e-9));
    REQUIRE(profile.on(0));
    CHECK(profile.on(0)->width == fromMm(0.3));
    CHECK_THAT(profile.on(0)->delay, WithinAbs(6, 1e-9));
    CHECK(found(board, "tuning_profile_missing") == 0);
    fs::remove_all(folder);
}
