// Parts from a database or a server, by the files of KiCad.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "ctrleda/core/BasicLibrary.h"
#include "ctrleda/core/PinSwap.h"
#include "ctrleda/io/PartSource.h"

#include <nlohmann/json.hpp>

using namespace ctrleda;
using namespace ctrleda::io;

namespace {

const char* kDatabase = R"({"meta": {"version": 1}, "name": "Company", "description": "All of it", "cache": {"max_age": 60},
  "source": {"type": "odbc", "dsn": "", "username": "", "password": "", "timeout_seconds": 2, "connection_string": "Driver={SQLite3};Database=${CWD}/parts.sqlite"},
  "libraries": [{"name": "Resistors", "table": "Resistors", "key": "Part ID", "symbols": "Symbols", "footprints": "Footprints", "pins": "Pins",
    "properties": {"description": "Description", "exclude_from_bom": "NoBom"},
    "fields": [{"column": "MPN", "name": "MPN", "visible_on_add": false, "inherit_properties": true}, {"column": "Value", "name": "Value"}, {"column": "Power Rating", "name": "Power"}]}]})";

}  // namespace

TEST_CASE("A source of parts is read and written as KiCad keeps it", "[partsource]") {
    PartSource source = readPartSource(kDatabase);
    CHECK(source.kind == PartSource::Kind::Odbc);
    CHECK(source.name == "Company");
    REQUIRE(source.tables.size() == 1);
    CHECK(source.tables[0].key == "Part ID");
    CHECK(source.tables[0].description == "Description");
    REQUIRE(source.tables[0].columns.size() == 3);
    CHECK(source.tables[0].columns[2] == PartSource::Column{"Power Rating", "Power"});
    // A database of SQLite needs no ODBC.
    const PartSource home = atHome(source, "/data/parts");
    CHECK(home.kind == PartSource::Kind::Sqlite);
    CHECK(home.path == "/data/parts/parts.sqlite");
    source.tables[0].columns[2].field = "Rating";
    source.tables[0].columns.push_back({"Tolerance", "Tolerance"});
    const std::string text = writePartSource(source);
    const PartSource again = readPartSource(text);
    CHECK(again.tables == source.tables);
    // What this program does not know stays.
    const auto j = nlohmann::json::parse(text);
    CHECK(j["cache"]["max_age"] == 60);
    CHECK(j["libraries"][0]["fields"][0]["inherit_properties"] == true);
    CHECK(j["libraries"][0]["properties"]["exclude_from_bom"] == "NoBom");
    CHECK_THROWS(readPartSource("{}"));
    CHECK_THROWS(readPartSource("nothing"));
    CHECK_THROWS(readPartSource(R"({"source": {"type": "carrier pigeon"}})"));
    const PartSource web = readPartSource(R"({"name": "Server", "source": {"type": "REST_API", "api_version": "v1", "root_url": "https://parts.test/api", "token": "abc"}})");
    CHECK(web.kind == PartSource::Kind::Web);
    CHECK(sourceAddress(web, "categories.json") == "https://parts.test/api/v1/categories.json");
    CHECK(readPartSource(writePartSource(web)).token == "abc");
}

TEST_CASE("Rows of a database become parts of the library", "[partsource]") {
    const PartSource source = readPartSource(kDatabase);
    const auto row = [&](const std::string& id, const std::string& symbol, const std::string& value, const std::string& pins = {}) {
        return partOfRow(source.tables[0], {{"Part ID", id}, {"Symbols", symbol}, {"Footprints", "Resistor_SMD:R_0603_1608Metric; Resistor_SMD:R_0805_2012Metric"}, {"MPN", "ABC-" + id}, {"Value", value}, {"Power Rating", "0.1 W"}, {"Description", "Thick film"}, {"Pins", pins}});
    };
    auto symbols = core::basicSymbols();
    REQUIRE(symbols.count("R"));
    std::vector<std::string> notes;
    const auto parts = partsForLibrary({row("RES-001", "Device:R", "10k"), row("RES-002", "Device:Nowhere", "1k"), row("R", "Device:R", "1M"), row("RES-003", "Other:Nothing;Device:R", "", R"([{"sym": "1", "fp": ["2", "3"]}, {"sym": "2", "fp": "2"}])"), row("", "Device:R", "5")}, symbols, &notes);
    REQUIRE(parts.size() == 3);
    CHECK(parts[0].name == "RES-001");
    CHECK(parts[0].value == "10k");
    CHECK(parts[0].footprint == "R_0603_1608Metric");
    CHECK(parts[0].fields.at("other_footprints") == "R_0805_2012Metric");
    CHECK(parts[0].fields.at("mpn") == "ABC-RES-001");
    CHECK(parts[0].fields.at("Power") == "0.1 W");
    CHECK(parts[0].fields.at("description") == "Thick film");
    CHECK(parts[0].pins.size() == symbols.at("R").pins.size());
    CHECK(parts[1].name == "Resistors/R");   // the library has an R of its own
    CHECK(parts[2].value == "RES-003");      // no value: its name
    core::SchSymbol placed;
    placed.symbol = parts[2], placed.fields = parts[2].fields;
    CHECK(core::padsOfPin(placed, "1") == std::vector<std::string>{"2", "3"});
    REQUIRE(notes.size() == 2);
    CHECK(notes[1].find("Device:Nowhere") != std::string::npos);
}

TEST_CASE("The answers of a server become parts", "[partsource]") {
    const auto groups = groupsOf(R"([{"id": "1", "name": "Resistors", "description": "x"}, {"id": 2}])");
    REQUIRE(groups.size() == 2);
    CHECK(groups[1].name == "2");
    std::vector<bool> complete;
    const auto list = partsOfGroup(R"([{"id": "16", "name": "R 10k", "description": "Ten"}, {"id": "17", "symbolIdStr": "Device:R", "fields": {"value": {"value": "1k"}}}])", "Resistors", &complete);
    REQUIRE(list.size() == 2);
    CHECK(complete == std::vector<bool>{false, true});
    CHECK(list[0].group == "Resistors");
    const SourcePart part = partOfAnswer(R"({"id": "16", "name": "R 10k", "symbolIdStr": "Device:R", "exclude_from_bom": "False", "fields": {"footprint": {"value": "Resistor_SMD:R_0603", "visible": "False"},
      "value": {"value": "10k"}, "reference": {"value": "R"}, "MPN": {"value": "X1"}, "description": {"value": "Ten kiloohms"}},
      "pin_maps": [{"name": "turned", "entries": [{"pin": "1", "pad": "2"}, {"pin": "2", "pad": "1"}]}], "associated_footprints": [{"footprint": "Resistor_SMD:R_0603", "map": "turned"}]})", "Resistors");
    CHECK(part.description == "Ten kiloohms");
    const auto made = partsForLibrary({part}, core::basicSymbols());
    REQUIRE(made.size() == 1);
    CHECK(made[0].name == "R 10k");
    CHECK(made[0].value == "10k");
    CHECK(made[0].footprint == "R_0603");
    CHECK(made[0].fields.at("mpn") == "X1");
    CHECK(made[0].fields.count("reference") == 0);
    CHECK(made[0].fields.at("pin_map") == "1=2 2=1");
    CHECK_THROWS(groupsOf("<html>"));
    CHECK_THROWS(partOfAnswer("{}", "x"));
}
