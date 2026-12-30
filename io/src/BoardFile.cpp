#include "ctrleda/io/BoardFile.h"
#include "JobsJson.h"
#include "ctrleda/core/SchCheck.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <optional>
#include <stdexcept>
#include <string_view>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstring>

#include "ctrleda/core/Barcode.h"
#include "ctrleda/core/Checked.h"
#include "ctrleda/core/CustomRules.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/io/SheetLayout.h"
#include "ctrleda/io/Stl.h"

namespace ctrleda::io {
namespace {

using json = nlohmann::json;
using namespace ctrleda::core;

constexpr int kFormatVersion = 1;

json point(Point p) { return json::array({p.x, p.y}); }
// The JSON of a file, its numbers brought within what a board can have (see kFurthest): places and sizes are whole
// nanometres and are read as they stand.
json parsed(const std::string& text) {
    json whole = json::parse(text);
    std::vector<std::pair<json*, int>> open = {{&whole, 0}};
    while (!open.empty()) {
        json& value = *open.back().first;
        const int depth = open.back().second;
        open.pop_back();
        if (value.is_structured()) {
            // Sheets in sheets are read one in the other.
            if (depth > 1000) throw std::runtime_error("The file is damaged: it is nested too deep");
            for (json& inside : value) open.emplace_back(&inside, depth + 1);
        } else if (value.is_number_unsigned() ? value.get<std::uint64_t>() > static_cast<std::uint64_t>(kFurthest)
                                              : value.is_number() && std::abs(value.get<double>()) > static_cast<double>(kFurthest)) {
            value = value.get<double>() < 0 ? -kFurthest : kFurthest;
        }
    }
    return whole;
}

Point toPoint(const json& j) { return {j.at(0).get<Coord>(), j.at(1).get<Coord>()}; }

const char* name(PadType type) {
    switch (type) {
        case PadType::Smd: return "smd";
        case PadType::ThroughHole: return "through_hole";
        case PadType::Mechanical: return "mechanical";
    }
    return "smd";
}
const char* name(PadShape shape) {
    switch (shape) {
        case PadShape::Circle: return "circle";
        case PadShape::Rect: return "rect";
        case PadShape::Oval: return "oval";
        case PadShape::RoundRect: return "roundrect";
        case PadShape::Polygon: return "polygon";
    }
    return "rect";
}
PadType padType(const std::string& text) {
    if (text == "smd") return PadType::Smd;
    if (text == "through_hole") return PadType::ThroughHole;
    if (text == "mechanical") return PadType::Mechanical;
    throw std::runtime_error("Unknown pad type: " + text);
}
PadShape padShapeOf(const std::string& text) {
    if (text == "circle") return PadShape::Circle;
    if (text == "rect") return PadShape::Rect;
    if (text == "oval") return PadShape::Oval;
    if (text == "roundrect") return PadShape::RoundRect;
    if (text == "polygon") return PadShape::Polygon;
    throw std::runtime_error("Unknown pad shape: " + text);
}

// The 3D models of a file. Many footprints share one model, so models are
// written once, under a name, and footprints name theirs.
struct ModelTable {
    std::map<const Mesh3*, std::string> names;       // writing
    std::map<std::string, std::shared_ptr<const Mesh3>> models;

    std::string nameOf(const std::shared_ptr<const Mesh3>& model) {
        const auto known = names.find(model.get());
        if (known != names.end()) {
            return known->second;
        }
        const std::string base = model->source.empty() ? "model" : model->source;
        std::string name = base;
        for (int n = 2; models.count(name); ++n) {
            name = base + " (" + std::to_string(n) + ")";
        }
        names[model.get()] = name;
        models[name] = model;
        return name;
    }

    template <typename T>
    static std::string pack(const std::vector<T>& values) {  // 32-bit values, low byte first, in base64
        std::string bytes(values.size() * 4, '\0');
        for (std::size_t i = 0; i < values.size(); ++i) {
            std::uint32_t bits;
            std::memcpy(&bits, &values[i], 4);
            for (int k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<char>((bits >> (8 * k)) & 0xff);
        }
        return toBase64(bytes);
    }
    template <typename T>
    static std::vector<T> unpack(const std::string& text) {
        const std::string bytes = fromBase64(text);
        std::vector<T> values(bytes.size() / 4);
        for (std::size_t i = 0; i < values.size(); ++i) {
            std::uint32_t bits = 0;
            for (int k = 3; k >= 0; --k) bits = (bits << 8) | static_cast<unsigned char>(bytes[i * 4 + k]);
            std::memcpy(&values[i], &bits, 4);
        }
        return values;
    }

    // One model as a line of JSON text.
    static std::string line(const std::string& name, const Mesh3& mesh) {
        return json(name).dump() + ": " + json{{"source", mesh.source}, {"triangles", pack(mesh.vertices)}, {"colours", pack(mesh.colours)}}.dump();
    }
    void read(const json& j) {
        if (!j.contains("models")) {
            return;
        }
        for (const auto& [name, entry] : j["models"].items()) {
            Mesh3 mesh;
            mesh.source = entry.value("source", name);
            mesh.vertices = unpack<float>(entry.value("triangles", ""));
            mesh.colours = unpack<std::uint32_t>(entry.value("colours", ""));
            models[name] = finishMesh(std::move(mesh));
        }
    }
};

json graphicsJson(const std::vector<FootprintGraphic>& list) {
    json graphics = json::array();
    for (const FootprintGraphic& g : list) {
        json entry = {{"layer", drawLayerName(g.layer, g.back)}};
        if (g.width != 0) entry["width"] = g.width;
        if (g.group != 0) entry["group"] = g.group;
        if (g.id != 0) entry["id"] = g.id;
        switch (g.kind) {
            case FootprintGraphic::Kind::Line:
                entry["line"] = json::array({g.a.x, g.a.y, g.b.x, g.b.y});
                break;
            case FootprintGraphic::Kind::Arc:
                // The two ends and the height of the bow over the line between them.
                entry["arc"] = json::array({g.a.x, g.a.y, g.b.x, g.b.y, g.radius});
                break;
            case FootprintGraphic::Kind::Circle:
                entry["circle"] = json::array({g.a.x, g.a.y, g.radius});
                if (g.filled) entry["filled"] = true;
                break;
            case FootprintGraphic::Kind::Polygon: {
                json corners = json::array();
                for (Point p : g.points) corners.push_back(point(p));
                entry["polygon"] = corners;
                if (g.filled) entry["filled"] = true;
                break;
            }
            case FootprintGraphic::Kind::Text:
                entry["text"] = g.text;
                entry["at"] = point(g.a);
                entry["size"] = g.size;
                if (g.rotation != 0) entry["rotation"] = g.rotation;
                if (g.stretch != 1) entry["stretch"] = g.stretch;
                if (g.align != 0) entry["align"] = g.align < 0 ? "left" : "right";
                if (g.valign != 0) entry["valign"] = g.valign < 0 ? "bottom" : "top";
                if (g.mirrored) entry["mirrored"] = true;
                if (!g.font.empty()) entry["font"] = g.font;
                break;
        }
        graphics.push_back(entry);
    }
    return graphics;
}

std::vector<FootprintGraphic> graphicsFrom(const json& list) {
    std::vector<FootprintGraphic> result;
    for (const json& entry : list) {
        FootprintGraphic g;
        if (!parseDrawLayer(entry.value("layer", ""), g.layer, g.back)) continue;
        g.width = entry.value("width", Coord{0});
        g.group = entry.value("group", 0);
        if (entry.contains("id") && entry["id"].is_number_integer()) g.id = std::max(0, entry["id"].get<int>());
        g.filled = entry.value("filled", false);
        if (entry.contains("line")) {
            const json& l = entry["line"];
            g.a = {l.at(0).get<Coord>(), l.at(1).get<Coord>()};
            g.b = {l.at(2).get<Coord>(), l.at(3).get<Coord>()};
        } else if (entry.contains("arc")) {
            const json& l = entry["arc"];
            g.kind = FootprintGraphic::Kind::Arc;
            g.a = {l.at(0).get<Coord>(), l.at(1).get<Coord>()};
            g.b = {l.at(2).get<Coord>(), l.at(3).get<Coord>()};
            g.radius = l.at(4).get<Coord>();
        } else if (entry.contains("circle")) {
            const json& c = entry["circle"];
            g.kind = FootprintGraphic::Kind::Circle;
            g.a = {c.at(0).get<Coord>(), c.at(1).get<Coord>()};
            g.radius = c.at(2).get<Coord>();
        } else if (entry.contains("polygon")) {
            g.kind = FootprintGraphic::Kind::Polygon;
            for (const json& corner : entry["polygon"]) g.points.push_back(toPoint(corner));
        } else if (entry.contains("text")) {
            g.kind = FootprintGraphic::Kind::Text;
            g.text = entry["text"].get<std::string>();
            if (entry.contains("at")) g.a = toPoint(entry["at"]);
            g.size = entry.value("size", Coord{1'000'000});
            g.rotation = entry.value("rotation", 0.0);
            g.stretch = entry.value("stretch", 1.0);
            {
                const std::string align = entry.value("align", std::string());
                g.align = align == "left" ? -1 : align == "right" ? 1 : 0;
                const std::string valign = entry.value("valign", std::string());
                g.valign = valign == "bottom" ? -1 : valign == "top" ? 1 : 0;
            }
            g.mirrored = entry.value("mirrored", false);
            g.font = entry.value("font", std::string());
        } else {
            continue;
        }
        result.push_back(g);
    }
    return result;
}

// A layer of Pad::forms and Via::sizes: "far", "inner" or its number.
std::string formLayerName(int layer) { return layer == core::kFarForm ? "far" : layer == core::kInnerForms ? "inner" : std::to_string(layer); }
std::optional<int> formLayerOf(const std::string& name) {
    if (name == "far") return core::kFarForm;
    if (name == "inner") return core::kInnerForms;
    const int number = std::atoi(name.c_str());
    return number > 0 && number < 64 ? std::optional<int>(number) : std::nullopt;
}

// Pads name their net, so a file stays right when nets are added or removed by hand.
json footprintJson(const Footprint& footprint, const Board* board, ModelTable* table = nullptr) {
    json pads = json::array();
    for (const Pad& pad : footprint.pads) {
        json entry = {{"name", pad.name}, {"type", name(pad.type)}, {"shape", name(pad.shape)},
                      {"at", point(pad.offset)}, {"size", json::array({pad.width, pad.height})}};
        if (pad.rotation != 0) entry["rotation"] = pad.rotation;
        if (pad.drill != 0) entry["drill"] = pad.drill;
        if (core::padSlot(pad)) entry["drill_height"] = pad.drillHeight;
        if (pad.shape == PadShape::RoundRect) entry["corner_ratio"] = pad.cornerRatio;
        if (pad.opposite) entry["opposite"] = true;
        if (pad.maskExpansion) entry["mask_expansion"] = *pad.maskExpansion;
        if (pad.pasteShrink) entry["paste_shrink"] = *pad.pasteShrink;
        if (pad.noPaste) entry["no_paste"] = true;
        if (pad.dieLength > 0) entry["die_length"] = pad.dieLength;
        if (pad.dieDelay > 0) entry["die_delay"] = pad.dieDelay;
        if (pad.use != core::PadUse::Usual) entry["use"] = core::padUseName(pad.use);
        if (pad.innerWhereUsed) entry["inner_where_used"] = true;
        if (pad.clearance) entry["clearance"] = *pad.clearance;
        if (pad.pour) entry["pour"] = *pad.pour == core::PadConnection::Solid ? "solid" : *pad.pour == core::PadConnection::Thermal ? "thermal" : "none";
        if (pad.shape == PadShape::Polygon) {
            entry["outline"] = json::array();
            for (Point p : pad.outline) entry["outline"].push_back(json::array({p.x, p.y}));
        }
        for (const auto& [layer, form] : pad.forms) {
            json& one = entry["forms"][formLayerName(layer)];
            one = {{"shape", name(form.shape)}, {"size", json::array({form.width, form.height})}};
            if (form.shape == PadShape::RoundRect) one["corner_ratio"] = form.cornerRatio;
            if (form.shape == PadShape::Polygon) for (Point p : form.outline) one["outline"].push_back(json::array({p.x, p.y}));
        }
        if (board && pad.net > 0) entry["net"] = board->nets[pad.net].name;
        pads.push_back(entry);
    }
    json result = {{"name", footprint.name}, {"pads", pads}};
    if (!footprint.graphics.empty()) {
        const json graphics = graphicsJson(footprint.graphics);
        result["graphics"] = graphics;
    }
    if (board) {
        result["reference"] = footprint.reference;
        result["at"] = point(footprint.position);
        result["rotation"] = footprint.rotation;
        result["side"] = footprint.side == Side::Front ? "front" : "back";
    }
    if (!footprint.value.empty()) result["value"] = footprint.value;
    if (footprint.doNotPlace) result["do_not_place"] = true;
    if (footprint.locked) result["locked"] = true;
    if (footprint.fitted) result["fitted"] = true;
    if (footprint.group != 0) result["group"] = footprint.group;
    if (footprint.maskExpansion) result["mask_expansion"] = *footprint.maskExpansion;
    if (footprint.pasteShrink) result["paste_shrink"] = *footprint.pasteShrink;
    if (!footprint.netTies.empty()) result["net_ties"] = footprint.netTies;
    if (footprint.maskBridges) result["mask_bridges"] = true;
    if (!footprint.jumpers.empty()) result["jumpers"] = footprint.jumpers;
    if (footprint.sameNamesJoined) result["same_names_joined"] = true;
    if (!footprint.partClasses.empty()) result["part_classes"] = footprint.partClasses;
    if (footprint.mounting != core::Mounting::Unsaid) result["mounting"] = footprint.mounting == core::Mounting::Surface ? "surface" : "through_hole";
    if (footprint.silk != SilkShown::All) result["silkscreen"] = footprint.silk == SilkShown::None ? "none" : "no_texts";
    if (!footprint.fields.empty()) result["fields"] = footprint.fields;
    if (!footprint.schematicFields.empty()) result["schematic_fields"] = footprint.schematicFields;
    if (table && footprint.model) result["model"] = table->nameOf(footprint.model);
    else if (!footprint.modelName.empty()) result["model"] = footprint.modelName;  // read from a model file when needed
    else if (footprint.model) result["model"] = footprint.model->source;
    const auto placed = [](const ModelPlacement& p) {
        return json{{"offset", {p.offset[0], p.offset[1], p.offset[2]}}, {"rotate", {p.rotate[0], p.rotate[1], p.rotate[2]}}, {"scale", {p.scale[0], p.scale[1], p.scale[2]}}};
    };
    if (!footprint.modelPlacement.identity()) result["model_placement"] = placed(footprint.modelPlacement);
    if (!footprint.places.empty()) {
        json& places = result["places"] = json::array();
        for (const EnclosurePlace& place : footprint.places) {
            json rings = json::array(), holes = json::array();
            for (const auto& ring : place.rings) {
                json points = json::array();
                for (Point p : ring) points.push_back(point(p));
                rings.push_back(points);
            }
            for (const auto& [at, width] : place.holes) holes.push_back({at.x, at.y, width});
            json entry = {{"name", place.name}, {"rings", rings}, {"holes", holes}, {"origin", place.origin}, {"x", place.x}, {"y", place.y}};
            if (place.thickness > 0) entry["thickness"] = place.thickness;
            for (const EnclosureFitting& fitting : place.fittings) {
                json part = {{"footprint", fitting.footprint}, {"reference", fitting.reference}, {"at", point(fitting.at)}};
                if (!fitting.value.empty()) part["value"] = fitting.value;
                if (fitting.rotation != 0) part["rotation"] = fitting.rotation;
                if (fitting.side == Side::Back) part["side"] = "back";
                entry["fittings"].push_back(part);
            }
            places.push_back(entry);
        }
        if (footprint.place != 0) result["place"] = footprint.place;
        for (const EnclosureNeighbour& other : footprint.neighbours) result["neighbours"].push_back({{"place", other.place}, {"file", other.file}});
    }
    for (const Footprint::FurtherModel& further : footprint.furtherModels) {
        json entry = {{"model", further.name}};
        if (!further.placement.identity()) entry["model_placement"] = placed(further.placement);
        result["further_models"].push_back(entry);
    }
    return result;
}

Footprint footprintFrom(const json& j, Board* board, const ModelTable* table = nullptr) {
    Footprint footprint;
    footprint.name = j.value("name", "");
    footprint.reference = j.value("reference", "");
    footprint.value = j.value("value", "");
    if (j.contains("at")) footprint.position = toPoint(j["at"]);
    footprint.rotation = j.value("rotation", 0.0);
    footprint.side = j.value("side", "front") == "back" ? Side::Back : Side::Front;
    footprint.doNotPlace = j.value("do_not_place", false);
    footprint.locked = j.value("locked", false);
    footprint.fitted = j.value("fitted", false);
    footprint.group = j.value("group", 0);
    if (const std::string silk = j.value("silkscreen", "all"); silk != "all") footprint.silk = silk == "none" ? SilkShown::None : SilkShown::NoTexts;
    if (j.contains("mask_expansion")) footprint.maskExpansion = j["mask_expansion"].get<Coord>();
    if (j.contains("paste_shrink")) footprint.pasteShrink = j["paste_shrink"].get<Coord>();
    if (j.contains("net_ties")) footprint.netTies = j["net_ties"].get<std::vector<std::vector<std::string>>>();
    footprint.maskBridges = j.value("mask_bridges", false);
    if (j.contains("jumpers")) footprint.jumpers = j["jumpers"].get<std::vector<std::vector<std::string>>>();
    footprint.sameNamesJoined = j.value("same_names_joined", false);
    footprint.partClasses = j.value("part_classes", std::set<std::string>{});
    if (const std::string mounting = j.value("mounting", std::string()); !mounting.empty()) footprint.mounting = mounting == "surface" ? core::Mounting::Surface : core::Mounting::ThroughHole;
    if (j.contains("fields")) footprint.fields = j["fields"].get<std::map<std::string, std::string>>();
    if (j.contains("schematic_fields")) footprint.schematicFields = j["schematic_fields"].get<std::set<std::string>>();
    if (j.contains("model")) {
        footprint.modelName = j["model"].get<std::string>();
        if (table) {
            const auto found = table->models.find(footprint.modelName);
            if (found != table->models.end()) footprint.model = found->second;
        }
    }
    const auto placementIn = [](const json& owner, ModelPlacement& placement) {
        if (!owner.contains("model_placement") || !owner["model_placement"].is_object()) return;
        const json& from = owner["model_placement"];
        const auto three = [&](const char* key, double* into) {
            if (from.contains(key) && from[key].is_array() && from[key].size() == 3) {
                for (std::size_t i = 0; i < 3; ++i) into[i] = from[key][i].get<double>();
            }
        };
        three("offset", placement.offset);
        three("rotate", placement.rotate);
        three("scale", placement.scale);
    };
    placementIn(j, footprint.modelPlacement);
    for (const json& entry : j.value("places", json::array())) {
        EnclosurePlace place;
        place.name = entry.value("name", "");
        for (const json& ring : entry.value("rings", json::array())) {
            std::vector<Point> points;
            for (const json& p : ring) points.push_back(toPoint(p));
            place.rings.push_back(points);
        }
        for (const json& hole : entry.value("holes", json::array())) {
            place.holes.push_back({{hole.at(0).get<Coord>(), hole.at(1).get<Coord>()}, hole.at(2).get<Coord>()});
        }
        place.origin = entry.value("origin", place.origin);
        place.x = entry.value("x", place.x);
        place.y = entry.value("y", place.y);
        place.thickness = std::max<Coord>(0, entry.value("thickness", Coord{0}));
        for (const json& part : entry.value("fittings", json::array())) {
            place.fittings.push_back({part.value("footprint", ""), part.value("reference", ""), part.value("value", ""), toPoint(part.at("at")),
                                      part.value("rotation", 0.0), part.value("side", "front") == "back" ? Side::Back : Side::Front});
        }
        footprint.places.push_back(place);
    }
    footprint.place = std::clamp(j.value("place", 0), 0, std::max(0, static_cast<int>(footprint.places.size()) - 1));
    for (const json& entry : j.value("neighbours", json::array())) {
        footprint.neighbours.push_back({entry.value("place", ""), entry.value("file", ""), nullptr});
    }
    for (const json& entry : j.value("further_models", json::array())) {
        Footprint::FurtherModel further;
        further.name = entry.value("model", "");
        placementIn(entry, further.placement);
        if (!further.name.empty()) footprint.furtherModels.push_back(further);
    }
    for (const json& entry : j.at("pads")) {
        Pad pad;
        pad.name = entry.value("name", "");
        pad.type = padType(entry.value("type", "smd"));
        pad.shape = padShapeOf(entry.value("shape", "rect"));
        pad.offset = toPoint(entry.at("at"));
        pad.width = entry.at("size").at(0).get<Coord>();
        pad.height = entry.at("size").at(1).get<Coord>();
        pad.rotation = entry.value("rotation", 0.0);
        pad.drill = entry.value("drill", Coord{0});
        pad.drillHeight = entry.value("drill_height", Coord{0});
        pad.cornerRatio = entry.value("corner_ratio", 0.25);
        pad.opposite = entry.value("opposite", false);
        if (entry.contains("mask_expansion")) pad.maskExpansion = entry["mask_expansion"].get<Coord>();
        if (entry.contains("paste_shrink")) pad.pasteShrink = entry["paste_shrink"].get<Coord>();
        pad.noPaste = entry.value("no_paste", false);
        pad.dieLength = std::max<Coord>(0, entry.value("die_length", Coord{0})), pad.dieDelay = std::max(0.0, entry.value("die_delay", 0.0));
        pad.use = core::padUseFromName(entry.value("use", std::string()));
        pad.innerWhereUsed = entry.value("inner_where_used", false);
        if (entry.contains("clearance")) pad.clearance = std::max<Coord>(0, entry["clearance"].get<Coord>());
        if (const std::string pour = entry.value("pour", std::string()); !pour.empty()) {
            pad.pour = pour == "solid" ? core::PadConnection::Solid : pour == "none" ? core::PadConnection::None : core::PadConnection::Thermal;
        }
        for (const json& p : entry.value("outline", json::array())) {
            if (p.is_array() && p.size() == 2) pad.outline.push_back({p[0].get<Coord>(), p[1].get<Coord>()});
        }
        if (pad.shape == PadShape::Polygon && pad.outline.size() < 3) pad.shape = PadShape::Rect;
        if (entry.contains("forms") && entry["forms"].is_object()) {
            for (const auto& [key, one] : entry["forms"].items()) {
                const std::optional<int> layer = formLayerOf(key);
                if (!layer || !one.is_object()) continue;
                core::PadForm form;
                form.shape = padShapeOf(one.value("shape", "circle"));
                form.width = std::max<Coord>(0, one.at("size").at(0).get<Coord>()), form.height = std::max<Coord>(0, one.at("size").at(1).get<Coord>());
                form.cornerRatio = one.value("corner_ratio", 0.25);
                for (const json& p : one.value("outline", json::array())) if (p.is_array() && p.size() == 2) form.outline.push_back({p[0].get<Coord>(), p[1].get<Coord>()});
                if (form.shape == PadShape::Polygon && form.outline.size() < 3) form.shape = PadShape::Rect;
                pad.forms[*layer] = std::move(form);
            }
        }
        if (board && entry.contains("net")) pad.net = board->addNet(entry["net"].get<std::string>());
        footprint.pads.push_back(pad);
    }
    if (j.contains("graphics")) {
        footprint.graphics = graphicsFrom(j["graphics"]);
    }
    return footprint;
}

// How a line is drawn, where it is not drawn as the others are: "width" in nanometres, "colour", "stroke".
void lookToJson(Coord width, const std::string& colour, SymbolGraphic::Stroke stroke, json& entry) {
    if (stroke != SymbolGraphic::Stroke::Default) {
        entry["stroke"] = stroke == SymbolGraphic::Stroke::Solid ? "solid" : stroke == SymbolGraphic::Stroke::Dotted ? "dotted" : "dashed";
    }
    if (width != 0) entry["width"] = width;
    if (!colour.empty()) entry["colour"] = colour;
}
void lookFromJson(const json& entry, Coord& width, std::string& colour, SymbolGraphic::Stroke& stroke) {
    const std::string name = entry.value("stroke", std::string());
    stroke = name == "solid" ? SymbolGraphic::Stroke::Solid : name == "dotted" ? SymbolGraphic::Stroke::Dotted
             : name == "dashed" ? SymbolGraphic::Stroke::Dashed : SymbolGraphic::Stroke::Default;
    width = std::max<Coord>(0, entry.value("width", Coord{0}));
    colour = entry.value("colour", std::string());
}

json symbolDefJson(const SymbolDef& symbol) {
    json pins = json::array();
    for (const SymbolPin& pin : symbol.pins) {
        json entry = {{"number", pin.number}, {"name", pin.name}, {"at", point(pin.at)}, {"angle", pin.angle},
                      {"length", pin.length}};
        if (pin.hidden) entry["hidden"] = true;
        if (pin.type != PinType::Unspecified) entry["type"] = pinTypeName(pin.type);
        if (pin.unit != 0) entry["unit"] = pin.unit;
        if (!(pin.nameShift == Point{})) entry["name_shift"] = point(pin.nameShift);
        if (!(pin.numberShift == Point{})) entry["number_shift"] = point(pin.numberShift);
        pins.push_back(entry);
    }
    json graphics = json::array();
    for (const SymbolGraphic& graphic : symbol.graphics) {
        switch (graphic.kind) {
            case SymbolGraphic::Kind::Line:
                graphics.push_back({{"line", json::array({graphic.a.x, graphic.a.y, graphic.b.x, graphic.b.y})}});
                break;
            case SymbolGraphic::Kind::Rect:
                graphics.push_back({{"rect", json::array({graphic.a.x, graphic.a.y, graphic.b.x, graphic.b.y})},
                                    {"filled", graphic.filled}});
                break;
            case SymbolGraphic::Kind::Circle:
                graphics.push_back({{"circle", json::array({graphic.a.x, graphic.a.y, graphic.radius})},
                                    {"filled", graphic.filled}});
                break;
            case SymbolGraphic::Kind::Arc:  // start, end, the height of the bow
                graphics.push_back({{"arc", json::array({graphic.a.x, graphic.a.y, graphic.b.x, graphic.b.y, graphic.radius})}});
                break;
            case SymbolGraphic::Kind::Polygon: {  // x y of each corner
                json corners = json::array();
                for (Point p : graphic.points) {
                    corners.push_back(p.x);
                    corners.push_back(p.y);
                }
                graphics.push_back({{"polygon", corners}, {"filled", graphic.filled}});
                break;
            }
            case SymbolGraphic::Kind::Text:  // centred on its point, the height of its letters
                graphics.push_back({{"text", graphic.text}, {"at", json::array({graphic.a.x, graphic.a.y})}, {"size", graphic.radius}});
                break;
        }
        if (graphic.unit != 0) graphics.back()["unit"] = graphic.unit;
        lookToJson(graphic.width, graphic.colour, graphic.stroke, graphics.back());
    }
    json result = {{"name", symbol.name}, {"prefix", symbol.prefix}, {"pins", pins}, {"graphics", graphics}};
    if (!symbol.footprint.empty()) result["footprint"] = symbol.footprint;
    if (!symbol.value.empty()) result["value"] = symbol.value;
    if (!symbol.fields.empty()) result["fields"] = symbol.fields;
    if (symbol.power) result["power"] = true;
    if (symbol.localPower) result["power_of_sheet"] = true;
    if (!symbol.jumpers.empty()) result["jumpers"] = symbol.jumpers;
    if (symbol.sameNumbersJoined) result["same_numbers_joined"] = true;
    if (symbol.units > 1) result["units"] = symbol.units;
    if (symbol.hidePinNames) result["hide_pin_names"] = true;
    if (symbol.hidePinNumbers) result["hide_pin_numbers"] = true;
    if (symbol.pinNameOffset != 600'000) result["pin_name_offset"] = symbol.pinNameOffset;
    return result;
}

SymbolDef symbolDefFrom(const json& j) {
    SymbolDef symbol;
    symbol.name = j.value("name", "");
    symbol.prefix = j.value("prefix", "U");
    symbol.footprint = j.value("footprint", "");
    symbol.power = j.value("power", false);
    symbol.localPower = j.value("power_of_sheet", false);
    if (j.contains("jumpers")) symbol.jumpers = j["jumpers"].get<std::vector<std::vector<std::string>>>();
    symbol.sameNumbersJoined = j.value("same_numbers_joined", false);
    symbol.value = j.value("value", "");
    symbol.units = std::max(1, j.value("units", 1));
    symbol.hidePinNames = j.value("hide_pin_names", false);
    symbol.hidePinNumbers = j.value("hide_pin_numbers", false);
    symbol.pinNameOffset = j.value("pin_name_offset", Coord{600'000});
    if (j.contains("fields")) symbol.fields = j["fields"].get<std::map<std::string, std::string>>();
    for (const json& entry : j.value("pins", json::array())) {
        SymbolPin pin;
        pin.number = entry.value("number", "");
        pin.name = entry.value("name", "");
        pin.at = toPoint(entry.at("at"));
        pin.angle = entry.value("angle", 0);
        pin.length = entry.value("length", kSchematicGrid);
        pin.hidden = entry.value("hidden", false);
        pin.type = pinTypeFromName(entry.value("type", std::string()));
        pin.unit = entry.value("unit", 0);
        if (entry.contains("name_shift")) pin.nameShift = toPoint(entry.at("name_shift"));
        if (entry.contains("number_shift")) pin.numberShift = toPoint(entry.at("number_shift"));
        symbol.pins.push_back(pin);
    }
    splitStackedPins(symbol);   // in parts converted from KiCad before this was known
    for (const json& entry : j.value("graphics", json::array())) {
        SymbolGraphic graphic;
        lookFromJson(entry, graphic.width, graphic.colour, graphic.stroke);
        graphic.filled = entry.value("filled", false);
        graphic.unit = entry.value("unit", 0);
        if (entry.contains("line")) {
            graphic.kind = SymbolGraphic::Kind::Line;
            graphic.a = {entry["line"].at(0).get<Coord>(), entry["line"].at(1).get<Coord>()};
            graphic.b = {entry["line"].at(2).get<Coord>(), entry["line"].at(3).get<Coord>()};
        } else if (entry.contains("rect")) {
            graphic.kind = SymbolGraphic::Kind::Rect;
            graphic.a = {entry["rect"].at(0).get<Coord>(), entry["rect"].at(1).get<Coord>()};
            graphic.b = {entry["rect"].at(2).get<Coord>(), entry["rect"].at(3).get<Coord>()};
        } else if (entry.contains("arc") && entry["arc"].size() == 5) {
            graphic.kind = SymbolGraphic::Kind::Arc;
            graphic.a = {entry["arc"].at(0).get<Coord>(), entry["arc"].at(1).get<Coord>()};
            graphic.b = {entry["arc"].at(2).get<Coord>(), entry["arc"].at(3).get<Coord>()};
            graphic.radius = entry["arc"].at(4).get<Coord>();
        } else if (entry.contains("polygon") && entry["polygon"].size() >= 6 && entry["polygon"].size() % 2 == 0) {
            graphic.kind = SymbolGraphic::Kind::Polygon;
            for (std::size_t i = 0; i + 1 < entry["polygon"].size(); i += 2) {
                graphic.points.push_back({entry["polygon"].at(i).get<Coord>(), entry["polygon"].at(i + 1).get<Coord>()});
            }
        } else if (entry.contains("circle")) {
            graphic.kind = SymbolGraphic::Kind::Circle;
            graphic.a = {entry["circle"].at(0).get<Coord>(), entry["circle"].at(1).get<Coord>()};
            graphic.radius = entry["circle"].at(2).get<Coord>();
        } else if (entry.contains("text") && entry["text"].is_string() && entry.contains("at")) {
            graphic.kind = SymbolGraphic::Kind::Text;
            graphic.text = entry["text"].get<std::string>();
            graphic.a = {entry["at"].at(0).get<Coord>(), entry["at"].at(1).get<Coord>()};
            graphic.radius = entry.value("size", Coord{1'270'000});
        } else {
            continue;
        }
        symbol.graphics.push_back(graphic);
    }
    return symbol;
}

}  // namespace

json frameJson(const FrameTemplate& frame) {
    json lines = json::array(), texts = json::array();
    for (const FrameLine& line : frame.lines) {
        lines.push_back(json::array({line.x1, line.y1, line.x2, line.y2, line.width}));
    }
    for (const FrameText& text : frame.texts) {
        json entry = {{"at", json::array({text.x, text.y})}, {"text", text.text}, {"size", text.size}};
        if (text.bold) entry["bold"] = true;
        if (text.accent) entry["accent"] = true;
        texts.push_back(entry);
    }
    json result = {{"name", frame.name}, {"margin", frame.margin}, {"gap", frame.gap}, {"zones", frame.zones},
                   {"zone_size", frame.zoneSize}, {"block", json::array({frame.blockWidth, frame.blockHeight})},
                   {"lines", lines}, {"texts", texts}};
    if (!frame.images.empty()) {
        json images = json::array();
        for (const FrameImage& image : frame.images) {
            images.push_back({{"at", json::array({image.x, image.y})}, {"size", json::array({image.width, image.height})},
                              {"type", image.type}, {"name", image.name}, {"data", image.data}});
        }
        result["images"] = images;
    }
    return result;
}

FrameTemplate frameFrom(const json& j) {
    FrameTemplate frame;
    frame.name = j.value("name", std::string("Frame"));
    frame.margin = std::clamp(j.value("margin", 2.0), 0.0, 50.0);
    frame.gap = std::clamp(j.value("gap", 1.0), 0.0, 20.0);
    frame.zones = j.value("zones", false);
    frame.zoneSize = std::clamp(j.value("zone_size", 50.0), 10.0, 500.0);
    if (j.contains("block") && j["block"].is_array() && j["block"].size() == 2) {
        frame.blockWidth = std::clamp(j["block"][0].get<double>(), 0.0, 400.0);
        frame.blockHeight = std::clamp(j["block"][1].get<double>(), 0.0, 200.0);
    }
    for (const json& entry : j.value("lines", json::array())) {
        if (!entry.is_array() || entry.size() < 4) continue;
        FrameLine line{entry[0].get<double>(), entry[1].get<double>(), entry[2].get<double>(), entry[3].get<double>()};
        if (entry.size() > 4) line.width = entry[4].get<double>();
        frame.lines.push_back(line);
    }
    for (const json& entry : j.value("texts", json::array())) {
        FrameText text;
        if (entry.contains("at") && entry["at"].is_array() && entry["at"].size() == 2) {
            text.x = entry["at"][0].get<double>();
            text.y = entry["at"][1].get<double>();
        }
        text.text = entry.value("text", "");
        text.size = std::clamp(entry.value("size", 2.5), 0.5, 50.0);
        text.bold = entry.value("bold", false);
        text.accent = entry.value("accent", false);
        frame.texts.push_back(text);
    }
    for (const json& entry : j.value("images", json::array())) {
        FrameImage image;
        if (entry.contains("at") && entry["at"].is_array() && entry["at"].size() == 2) {
            image.x = entry["at"][0].get<double>();
            image.y = entry["at"][1].get<double>();
        }
        if (entry.contains("size") && entry["size"].is_array() && entry["size"].size() == 2) {
            image.width = std::clamp(entry["size"][0].get<double>(), 0.5, 400.0);
            image.height = std::clamp(entry["size"][1].get<double>(), 0.5, 200.0);
        }
        const std::string type = entry.value("type", "png");
        image.type = type == "jpeg" || type == "svg" ? type : "png";
        image.name = entry.value("name", "");
        image.data = entry.value("data", "");
        // Only what base64 is made of: the data goes into the drawing as it is.
        if (!image.data.empty() && std::all_of(image.data.begin(), image.data.end(), [](unsigned char c) { return std::isalnum(c) || c == '+' || c == '/' || c == '='; })) {
            frame.images.push_back(image);
        }
    }
    return frame;
}

std::string writeFrame(const FrameTemplate& frame) {
    json j = frameJson(frame);
    j["format"] = "ctrlframe";
    return j.dump(1) + "\n";
}

FrameTemplate readFrame(const std::string& text) {
    try {
        const json j = parsed(text);
        if (j.value("format", "") != "ctrlframe") {
            throw std::runtime_error("This is not a frame file of ctrlEDA.");
        }
        return frameFrom(j);
    } catch (const json::exception& error) {
        throw std::runtime_error(std::string("The frame file cannot be read: ") + error.what());
    }
}

namespace {

json sheetJson(const SheetInfo& sheet) {
    json j = json::object();
    const auto put = [&](const char* key, const std::string& value) {
        if (!value.empty()) j[key] = value;
    };
    put("title", sheet.title);
    put("number", sheet.number);
    put("revision", sheet.revision);
    put("date", sheet.date);
    put("author", sheet.author);
    put("company", sheet.company);
    json comments = json::array();
    std::size_t used = 0;
    for (std::size_t i = 0; i < sheet.comments.size(); ++i) {
        if (!sheet.comments[i].empty()) used = i + 1;
    }
    for (std::size_t i = 0; i < used; ++i) comments.push_back(sheet.comments[i]);
    if (used > 0) j["comments"] = comments;
    j["paper"] = sheet.paper;
    if (sheet.paper == "User") j["user_size"] = {sheet.userWidth, sheet.userHeight};
    j["landscape"] = sheet.landscape;
    j["origin"] = point(sheet.origin);
    return j;
}

SheetInfo sheetFrom(const json& j) {
    SheetInfo sheet;
    sheet.title = j.value("title", "");
    sheet.number = j.value("number", "");
    sheet.revision = j.value("revision", "");
    sheet.date = j.value("date", "");
    sheet.author = j.value("author", "");
    sheet.company = j.value("company", "");
    if (j.contains("comments") && j["comments"].is_array()) {
        for (std::size_t i = 0; i < std::min<std::size_t>(9, j["comments"].size()); ++i) sheet.comments[i] = j["comments"][i].get<std::string>();
    }
    sheet.paper = j.value("paper", std::string());  // none: a file from before sheets had a paper, see schematicFrom()
    if (j.contains("user_size") && j["user_size"].is_array() && j["user_size"].size() == 2) {
        sheet.userWidth = j["user_size"][0].get<double>();
        sheet.userHeight = j["user_size"][1].get<double>();
    }
    sheet.landscape = j.value("landscape", true);
    if (j.contains("origin")) sheet.origin = toPoint(j["origin"]);
    return sheet;
}

json schematicJson(const Schematic& schematic) {
    json symbols = json::array();
    for (const SchSymbol& symbol : schematic.symbols) {
        json entry = {{"reference", symbol.reference}, {"value", symbol.value}, {"at", point(symbol.position)},
                      {"rotation", symbol.rotation}, {"symbol", symbolDefJson(symbol.symbol)}};
        if (!symbol.footprint.empty()) entry["footprint"] = symbol.footprint;
        if (symbol.mirror) entry["mirror"] = true;
        if (symbol.doNotPlace) entry["do_not_place"] = true;
        if (!symbol.fields.empty()) entry["fields"] = symbol.fields;
        if (!(symbol.referenceShift == Point{})) entry["reference_shift"] = point(symbol.referenceShift);
        if (!(symbol.valueShift == Point{})) entry["value_shift"] = point(symbol.valueShift);
        if (symbol.hideReference) entry["hide_reference"] = true;
        if (symbol.hideValue) entry["hide_value"] = true;
        if (symbol.referenceUpright) entry["reference_upright"] = true;
        if (symbol.valueUpright) entry["value_upright"] = true;
        if (symbol.referenceSize > 0) entry["reference_size"] = symbol.referenceSize;
        if (symbol.valueSize > 0) entry["value_size"] = symbol.valueSize;
        if (symbol.unit != 1) entry["unit"] = symbol.unit;
        if (symbol.id != 0) entry["id"] = symbol.id;
        symbols.push_back(entry);
    }
    json wires = json::array();
    for (const SchWire& wire : schematic.wires) {
        if (!wire.bus) wires.push_back(json::array({wire.a.x, wire.a.y, wire.b.x, wire.b.y}));
    }
    json buses = json::array();
    for (const SchWire& wire : schematic.wires) {
        if (wire.bus) buses.push_back(json::array({wire.a.x, wire.a.y, wire.b.x, wire.b.y}));
    }
    // Wires and buses drawn otherwise than the rest, by their number in those lists: older programs pass them over.
    json wireLines = json::array(), busLines = json::array();
    int wireNumber = 0, busNumber = 0;
    for (const SchWire& wire : schematic.wires) {
        const int number = wire.bus ? busNumber++ : wireNumber++;
        if (!wire.line.own()) continue;
        json entry = {{"of", number}};
        lookToJson(wire.line.width, wire.line.colour, wire.line.stroke, entry);
        (wire.bus ? busLines : wireLines).push_back(entry);
    }
    json texts = json::array();
    for (const SchText& text : schematic.texts) {
        json entry = {{"text", text.text}, {"at", point(text.at)}, {"size", text.size}};
        if (text.rotation != 0) entry["rotation"] = text.rotation;
        if (text.bold) entry["bold"] = true;
        if (text.italic) entry["italic"] = true;
        if (text.directive) entry["net_class"] = true;
        texts.push_back(entry);
    }
    json noConnects = json::array();
    for (Point at : schematic.noConnects) noConnects.push_back(point(at));
    json labels = json::array();
    for (const SchLabel& label : schematic.labels) {
        labels.push_back({{"net", label.net}, {"at", point(label.at)}});
        if (label.global) labels.back()["global"] = true;
        if (label.hierarchical) labels.back()["hierarchical"] = true;
        if ((label.global || label.hierarchical) && label.shape != LabelShape::Bidirectional) labels.back()["shape"] = labelShapeName(label.shape);
        if (label.rotation >= 0) labels.back()["rotation"] = label.rotation;
    }
    json result = {{"symbols", symbols}, {"wires", wires}, {"labels", labels}};
    if (!wireLines.empty()) result["wire_lines"] = wireLines;
    if (!busLines.empty()) result["bus_lines"] = busLines;
    if (!schematic.drawings.empty()) {
        json drawings = json::array();
        for (const SymbolGraphic& drawing : schematic.drawings) {
            json entry = {{"kind", drawing.kind == SymbolGraphic::Kind::Line ? "line" : drawing.kind == SymbolGraphic::Kind::Rect ? "rect" : drawing.kind == SymbolGraphic::Kind::Arc ? "arc"
                                   : drawing.kind == SymbolGraphic::Kind::Polygon ? "polygon" : "circle"},
                          {"a", point(drawing.a)}};
            if (drawing.kind == SymbolGraphic::Kind::Polygon) {
                json corners = json::array();
                for (Point p : drawing.points) corners.push_back(point(p));
                entry["points"] = corners;
            } else if (drawing.kind != SymbolGraphic::Kind::Circle) {
                entry["b"] = point(drawing.b);
            }
            if (drawing.kind == SymbolGraphic::Kind::Circle || drawing.kind == SymbolGraphic::Kind::Arc) entry["radius"] = drawing.radius;
            lookToJson(drawing.width, drawing.colour, drawing.stroke, entry);
            if (drawing.filled) entry["filled"] = true;
            if (drawing.area) {
                entry["area"] = json::object();
                if (!drawing.netClass.empty()) entry["area"]["net_class"] = drawing.netClass;
                if (!drawing.partClass.empty()) entry["area"]["part_class"] = drawing.partClass;
                if (drawing.notPlaced) entry["area"]["do_not_place"] = true;
            }
            drawings.push_back(entry);
        }
        result["drawings"] = drawings;
    }
    if (!schematic.images.empty()) {
        json images = json::array();
        for (const SchImage& image : schematic.images) {
            json entry = {{"at", point(image.at)}, {"width", image.width}, {"height", image.height}, {"data", toBase64(image.data)}};
            if (image.rotation != 0) entry["rotation"] = image.rotation;
            images.push_back(entry);
        }
        result["images"] = images;
    }
    if (!schematic.tables.empty()) {
        json tables = json::array();
        for (const SchTable& table : schematic.tables) {
            json entry = {{"at", point(table.at)}, {"columns", table.columns}, {"rows", table.rows}, {"cells", table.cells},
                          {"text_size", table.textSize}, {"header", table.header}};
            if (table.rotation != 0) entry["rotation"] = table.rotation;
            if (std::any_of(table.align.begin(), table.align.end(), [](const std::string& row) { return row.find_first_of("cr") != std::string::npos; })) entry["align"] = table.align;
            if (!table.merged.empty()) {
                entry["merged"] = json::array();
                for (const SchTable::Merge& m : table.merged) entry["merged"].push_back({m.row, m.column, m.rows, m.columns});
            }
            tables.push_back(entry);
        }
        result["tables"] = tables;
    }
    if (!buses.empty()) result["buses"] = buses;
    if (!texts.empty()) result["texts"] = texts;
    if (!noConnects.empty()) result["no_connects"] = noConnects;
    if (!schematic.busAliases.empty()) result["bus_aliases"] = schematic.busAliases;
    if (!(schematic.sheet == SheetInfo{}) || !schematic.empty()) result["sheet"] = sheetJson(schematic.sheet);
    if (!(schematic.frame == builtinFrame("ctrlEDA"))) result["frame"] = frameJson(schematic.frame);
    // Sheets drawn inside this one, each with its box.
    json sheets = json::array();
    for (std::size_t i = 0; i < std::min(schematic.boxes.size(), schematic.children.size()); ++i) {
        const SchSheetBox& box = schematic.boxes[i];
        json pins = json::array();
        for (const SheetPin& pin : box.pins) {
            pins.push_back({{"name", pin.name}, {"at", point(pin.at)}});
            if (pin.shape != LabelShape::Bidirectional) pins.back()["shape"] = labelShapeName(pin.shape);
        }
        sheets.push_back({{"name", box.name}, {"at", point(box.position)}, {"size", json::array({box.width, box.height})},
                          {"pins", pins}, {"schematic", schematicJson(schematic.children[i])}});
        if (!box.copyOf.empty()) sheets.back()["copy_of"] = box.copyOf;
        if (!box.drawing.empty()) sheets.back()["drawing"] = box.drawing;
    }
    if (!sheets.empty()) result["sheets"] = sheets;
    return result;
}

Schematic schematicFrom(const json& j) {
    Schematic schematic;
    for (const json& entry : j.value("symbols", json::array())) {
        SchSymbol symbol;
        symbol.reference = entry.value("reference", "");
        symbol.value = entry.value("value", "");
        symbol.footprint = entry.value("footprint", "");
        symbol.position = toPoint(entry.at("at"));
        symbol.rotation = entry.value("rotation", 0);
        symbol.mirror = entry.value("mirror", false);
        symbol.doNotPlace = entry.value("do_not_place", false);
        if (entry.contains("reference_shift")) symbol.referenceShift = toPoint(entry["reference_shift"]);
        if (entry.contains("value_shift")) symbol.valueShift = toPoint(entry["value_shift"]);
        symbol.hideReference = entry.value("hide_reference", false);
        symbol.hideValue = entry.value("hide_value", false);
        symbol.referenceUpright = entry.value("reference_upright", false);
        symbol.valueUpright = entry.value("value_upright", false);
        symbol.referenceSize = std::clamp<Coord>(entry.value("reference_size", Coord{0}), 0, 50'000'000);
        symbol.valueSize = std::clamp<Coord>(entry.value("value_size", Coord{0}), 0, 50'000'000);
        symbol.unit = std::max(1, entry.value("unit", 1));
        symbol.id = entry.value("id", 0);
        if (entry.contains("fields")) symbol.fields = entry["fields"].get<std::map<std::string, std::string>>();
        symbol.symbol = symbolDefFrom(entry.at("symbol"));
        schematic.symbols.push_back(symbol);
    }
    for (const json& wire : j.value("wires", json::array())) {
        schematic.wires.push_back({{wire.at(0).get<Coord>(), wire.at(1).get<Coord>()}, {wire.at(2).get<Coord>(), wire.at(3).get<Coord>()}});
    }
    for (const json& entry : j.value("drawings", json::array())) {
        SymbolGraphic drawing;
        const std::string kind = entry.value("kind", "line");
        drawing.kind = kind == "rect" ? SymbolGraphic::Kind::Rect : kind == "circle" ? SymbolGraphic::Kind::Circle : kind == "arc" ? SymbolGraphic::Kind::Arc
                       : kind == "polygon" ? SymbolGraphic::Kind::Polygon : SymbolGraphic::Kind::Line;
        drawing.a = toPoint(entry.at("a"));
        for (const json& corner : entry.value("points", json::array())) drawing.points.push_back(toPoint(corner));
        if (drawing.kind == SymbolGraphic::Kind::Polygon && drawing.points.size() < 3) continue;  // no shape
        if (entry.contains("b")) drawing.b = toPoint(entry["b"]);
        drawing.radius = entry.value("radius", Coord{0});
        lookFromJson(entry, drawing.width, drawing.colour, drawing.stroke);
        drawing.filled = entry.value("filled", false);
        if (entry.contains("area") && entry["area"].is_object()) {
            drawing.area = true, drawing.netClass = entry["area"].value("net_class", std::string()), drawing.partClass = entry["area"].value("part_class", std::string());
            drawing.notPlaced = entry["area"].value("do_not_place", false);
        }
        schematic.drawings.push_back(drawing);
    }
    for (const json& label : j.value("labels", json::array())) {
        SchLabel read{label.at("net").get<std::string>(), toPoint(label.at("at")), label.value("global", false)};
        read.hierarchical = label.value("hierarchical", false);
        labelShapeNamed(label.value("shape", std::string("bidirectional")), read.shape);
        read.rotation = label.value("rotation", -1);
        schematic.labels.push_back(read);
    }
    for (const json& entry : j.value("images", json::array())) {
        SchImage image;
        image.at = toPoint(entry.at("at"));
        image.width = entry.value("width", Coord{0});
        image.height = entry.value("height", Coord{0});
        image.data = fromBase64(entry.value("data", std::string()));
        image.rotation = ((entry.value("rotation", 0) % 360) + 360) % 360 / 90 * 90;
        if (!image.data.empty() && image.width > 0 && image.height > 0) schematic.images.push_back(image);
    }
    for (const json& entry : j.value("tables", json::array())) {
        SchTable table;
        table.at = toPoint(entry.at("at"));
        table.columns = entry.value("columns", std::vector<Coord>());
        table.rows = entry.value("rows", std::vector<Coord>());
        table.cells = entry.value("cells", std::vector<std::vector<std::string>>());
        table.textSize = entry.value("text_size", table.textSize);
        table.header = entry.value("header", true);
        table.rotation = ((entry.value("rotation", 0) % 360) + 360) % 360 / 90 * 90;
        if (entry.contains("align") && entry["align"].is_array()) {
            for (const json& row : entry["align"]) table.align.push_back(row.is_string() ? row.get<std::string>() : std::string());
        }
        for (const json& m : entry.value("merged", json::array())) {
            if (m.is_array() && m.size() == 4 && m[0].is_number_integer() && m[1].is_number_integer() && m[2].is_number_integer() && m[3].is_number_integer()) {
                table.merged.push_back({m[0].get<int>(), m[1].get<int>(), m[2].get<int>(), m[3].get<int>()});
            }
        }
        table.resize(static_cast<int>(table.rows.size()), static_cast<int>(table.columns.size()));   // every row as wide as the table
        schematic.tables.push_back(table);
    }
    for (const json& wire : j.value("buses", json::array())) {
        schematic.wires.push_back({{wire.at(0).get<Coord>(), wire.at(1).get<Coord>()}, {wire.at(2).get<Coord>(), wire.at(3).get<Coord>()}, true});
    }
    std::vector<std::size_t> numbers[2];
    for (std::size_t w = 0; w < schematic.wires.size(); ++w) numbers[schematic.wires[w].bus ? 1 : 0].push_back(w);
    for (const int bus : {0, 1}) {
        for (const json& entry : j.value(bus ? "bus_lines" : "wire_lines", json::array())) {
            const int of = entry.value("of", -1);
            if (of < 0 || of >= static_cast<int>(numbers[bus].size())) continue;
            SchLine& line = schematic.wires[numbers[bus][static_cast<std::size_t>(of)]].line;
            lookFromJson(entry, line.width, line.colour, line.stroke);
        }
    }
    for (const json& text : j.value("texts", json::array())) {
        SchText note;
        note.text = text.value("text", "");
        note.at = toPoint(text.at("at"));
        note.size = text.value("size", note.size);
        note.rotation = text.value("rotation", 0);
        note.bold = text.value("bold", false), note.italic = text.value("italic", false);
        note.directive = text.value("net_class", false);
        schematic.texts.push_back(note);
    }
    if (j.contains("bus_aliases") && j["bus_aliases"].is_object()) {
        for (const auto& [name, members] : j["bus_aliases"].items()) {
            if (members.is_string() && core::validBusAliasName(name)) schematic.busAliases[name] = members.get<std::string>();
        }
    }
    for (const json& at : j.value("no_connects", json::array())) {
        schematic.noConnects.push_back(toPoint(at));
    }
    if (j.contains("sheet")) schematic.sheet = sheetFrom(j["sheet"]);
    const bool noPaper = !j.contains("sheet") || schematic.sheet.paper.empty() || schematic.sheet.paper == "auto";
    if (j.contains("frame")) {
        schematic.frame = frameFrom(j["frame"]);
        // The standard frame as it was before it had its zones: it gets them, as it is drawn now.
        FrameTemplate older = builtinFrame("Standard");
        older.zones = false;
        if (schematic.frame == older) schematic.frame.zones = true;
    }
    for (const json& entry : j.value("sheets", json::array())) {
        SchSheetBox box;
        box.name = entry.value("name", "");
        box.copyOf = entry.value("copy_of", "");
        box.drawing = entry.value("drawing", "");
        if (entry.contains("at")) box.position = toPoint(entry["at"]);
        if (entry.contains("size") && entry["size"].is_array() && entry["size"].size() == 2) {
            box.width = entry["size"][0].get<Coord>();
            box.height = entry["size"][1].get<Coord>();
        }
        for (const json& pin : entry.value("pins", json::array())) {
            SheetPin read{pin.value("name", ""), toPoint(pin.at("at"))};
            labelShapeNamed(pin.value("shape", std::string("bidirectional")), read.shape);
            box.pins.push_back(read);
        }
        schematic.boxes.push_back(box);
        schematic.children.push_back(entry.contains("schematic") ? schematicFrom(entry["schematic"]) : Schematic{});
    }
    // The sheets of older files grew with the drawing: they get the smallest paper that holds it.
    if (noPaper) choosePaper(schematic);
    return schematic;
}

json anchorJson(const DimAnchor& anchor) {
    json j = {{"edge", anchor.edge}};
    switch (anchor.kind) {
        case DimAnchor::Kind::Board: j["board"] = true; break;
        case DimAnchor::Kind::Footprint: j["footprint"] = anchor.name; break;
        case DimAnchor::Kind::Part: j["part"] = anchor.name; break;
        case DimAnchor::Kind::Pad: j["pad"] = anchor.name; break;
    }
    return j;
}

DimAnchor anchorFrom(const json& j) {
    DimAnchor anchor;
    anchor.edge = j.value("edge", "centre");
    if (j.contains("footprint")) {
        anchor.kind = DimAnchor::Kind::Footprint;
        anchor.name = j["footprint"].get<std::string>();
    } else if (j.contains("part")) {
        anchor.kind = DimAnchor::Kind::Part;
        anchor.name = j["part"].get<std::string>();
    } else if (j.contains("pad")) {
        anchor.kind = DimAnchor::Kind::Pad;
        anchor.name = j["pad"].get<std::string>();
    }
    return anchor;
}

// A mesh is saved as its numbers (32-bit, low byte first) in base64.
json partJson(const MechPart& part) {
    json j = {{"name", part.name}, {"at", json::array({part.position.x, part.position.y, part.z})},
              {"rotation", part.rotation}, {"colour", part.colour}, {"opacity", part.opacity}};
    if (part.kind == MechPart::Kind::Mesh) {
        std::string bytes;
        if (part.mesh) {
            bytes.resize(part.mesh->size() * 4);
            for (std::size_t i = 0; i < part.mesh->size(); ++i) {
                std::uint32_t bits;
                std::memcpy(&bits, &(*part.mesh)[i], 4);
                for (int k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<char>((bits >> (8 * k)) & 0xff);
            }
        }
        j["mesh"] = toBase64(bytes);
        if (part.meshColours) j["mesh_colours"] = ModelTable::pack(*part.meshColours);
    } else {
        j["size"] = json::array({part.sizeX, part.sizeY, part.sizeZ});
        if (part.wall > 0) j["wall"] = part.wall;
        if (part.lid) j["lid"] = true;
        for (const MechPart::Opening& opening : part.openings) {
            json entry{{"side", opening.side}, {"along", opening.along}, {"up", opening.up}, {"size", json::array({opening.width, opening.height})}};
            if (opening.round) entry["round"] = true;
            j["openings"].push_back(entry);
        }
    }
    return j;
}

MechPart partFrom(const json& j) {
    MechPart part;
    part.name = j.value("name", "");
    part.position = {j.at("at").at(0).get<Coord>(), j.at("at").at(1).get<Coord>()};
    part.z = j.at("at").at(2).get<Coord>();
    part.rotation = j.value("rotation", 0.0);
    part.colour = j.value("colour", part.colour);
    part.opacity = j.value("opacity", 1.0);
    if (j.contains("mesh")) {
        part.kind = MechPart::Kind::Mesh;
        const std::string bytes = fromBase64(j["mesh"].get<std::string>());
        auto mesh = std::make_shared<std::vector<float>>(bytes.size() / 4);
        for (std::size_t i = 0; i < mesh->size(); ++i) {
            std::uint32_t bits = 0;
            for (int k = 3; k >= 0; --k) bits = (bits << 8) | static_cast<unsigned char>(bytes[i * 4 + k]);
            std::memcpy(&(*mesh)[i], &bits, 4);
        }
        mesh->resize(mesh->size() / 9 * 9);
        part.mesh = mesh;
        if (j.contains("mesh_colours")) {
            part.meshColours = std::make_shared<std::vector<std::uint32_t>>(ModelTable::unpack<std::uint32_t>(j["mesh_colours"].get<std::string>()));
        }
    } else {
        part.sizeX = j.at("size").at(0).get<Coord>();
        part.sizeY = j.at("size").at(1).get<Coord>();
        part.sizeZ = j.at("size").at(2).get<Coord>();
        part.wall = j.value("wall", Coord{0});
        part.lid = j.value("lid", false);
        const json openings = j.value("openings", json::array());
        for (const json& entry : openings) {
            MechPart::Opening opening;
            opening.side = entry.value("side", std::string("near"));
            opening.along = entry.value("along", Coord{0});
            opening.up = entry.value("up", Coord{0});
            if (entry.contains("size") && entry["size"].size() == 2) {
                opening.width = entry["size"][0].get<Coord>();
                opening.height = entry["size"][1].get<Coord>();
            }
            opening.round = entry.value("round", false);
            part.openings.push_back(opening);
        }
    }
    return part;
}

}  // namespace

std::string writeBoard(const Board& board) {
    json j;
    j["format"] = "ctrlboard";
    j["version"] = kFormatVersion;
    j["units"] = "nm";
    j["name"] = board.name;
    j["copper_layers"] = board.copperLayers;
    if (board.gridOrigin.x != 0 || board.gridOrigin.y != 0) j["grid_origin"] = {board.gridOrigin.x, board.gridOrigin.y};
    j["thickness"] = board.thickness;
    for (const Board::StackLayer& layer : board.stackup) {
        json entry = {{"name", layer.name}, {"thickness", layer.thickness}};
        if (layer.copper) entry["copper"] = true;
        else entry["epsilon"] = layer.epsilon;
        if (layer.loss > 0) entry["loss_tangent"] = layer.loss;
        if (layer.measuredAt > 0) entry["measured_at"] = layer.measuredAt;
        j["stackup"].push_back(entry);
    }
    if (board.signalFrequency > 0) j["signal_frequency"] = board.signalFrequency;
    j["outline"] = json::array();
    if (board.outlineIsPreset()) j["outline_preset"] = true;
    for (Point p : board.outline) j["outline"].push_back(point(p));
    j["rules"] = {{"clearance", board.rules.clearance}, {"track_width", board.rules.trackWidth},
                  {"via_diameter", board.rules.viaDiameter}, {"via_drill", board.rules.viaDrill},
                  {"edge_clearance", board.rules.edgeClearance},
                  {"min_track_width", board.rules.minTrackWidth}, {"min_via_drill", board.rules.minViaDrill},
                  {"hole_clearance", board.rules.holeClearance}, {"min_via_diameter", board.rules.minViaDiameter},
                  {"min_annular_ring", board.rules.minAnnularRing}, {"min_hole", board.rules.minHole},
                  {"hole_to_hole", board.rules.holeToHole}, {"silk_clearance", board.rules.silkClearance},
                  {"courtyard_clearance", board.rules.courtyardClearance},
                  {"diff_pair_skew", board.rules.diffPairSkew}};
    if (board.rules.diffPairGap > 0) j["rules"]["diff_pair_gap"] = board.rules.diffPairGap;
    if (board.rules.pairWidth > 0) j["rules"]["pair_width"] = board.rules.pairWidth;
    if (board.rules.pairGap > 0) j["rules"]["pair_gap"] = board.rules.pairGap;
    if (board.rules.diffPairUncoupled > 0) j["rules"]["diff_pair_uncoupled"] = board.rules.diffPairUncoupled;
    if (board.rules.neckWidth > 0) j["rules"]["neck_width"] = board.rules.neckWidth;
    if (board.rules.neckLength > 0) j["rules"]["neck_length"] = board.rules.neckLength;
    if (board.rules.microViaDiameter > 0 && board.rules.microViaDrill > 0) {
        j["rules"]["micro_via_diameter"] = board.rules.microViaDiameter;
        j["rules"]["micro_via_drill"] = board.rules.microViaDrill;
    }
    if (!board.rules.viasCovered) j["rules"]["vias_covered"] = false;
    if (!board.rules.viaSpans.empty()) {
        json spans = json::array();
        for (const auto& [first, last] : board.rules.viaSpans) spans.push_back({first, last});
        j["rules"]["via_spans"] = spans;
    }
    if (!board.rules.pairClearances.empty()) {
        j["rules"]["pair_clearances"] = json::array();
        for (const PairClearance& rule : board.rules.pairClearances) j["rules"]["pair_clearances"].push_back({{"a", rule.a}, {"b", rule.b}, {"clearance", rule.clearance}});
    }
    if (!board.rules.classes.empty()) {
        json classes = json::array();
        for (const NetClass& netClass : board.rules.classes) {
            json entry = {{"name", netClass.name}, {"nets", netClass.patterns}};
            if (netClass.clearance > 0) entry["clearance"] = netClass.clearance;
            if (netClass.trackWidth > 0) entry["track_width"] = netClass.trackWidth;
            if (netClass.viaDiameter > 0) entry["via_diameter"] = netClass.viaDiameter;
            if (netClass.viaDrill > 0) entry["via_drill"] = netClass.viaDrill;
            if (netClass.impedance > 0) entry["impedance"] = netClass.impedance;
            if (netClass.diffImpedance > 0) entry["diff_impedance"] = netClass.diffImpedance;
            if (netClass.coplanarGap > 0) entry["coplanar_gap"] = netClass.coplanarGap;
            if (netClass.pairWidth > 0) entry["pair_width"] = netClass.pairWidth;
            if (netClass.pairGap > 0) entry["pair_gap"] = netClass.pairGap;
            if (!netClass.tuningProfile.empty()) entry["tuning_profile"] = netClass.tuningProfile;
            classes.push_back(entry);
        }
        j["rules"]["classes"] = classes;
    }
    if (board.rules.maskExpansion != fromMm(0.05)) j["rules"]["mask_expansion"] = board.rules.maskExpansion;
    if (board.rules.pasteShrink != 0) j["rules"]["paste_shrink"] = board.rules.pasteShrink;
    if (board.rules.stencilThickness != fromMm(0.12)) j["rules"]["stencil_thickness"] = board.rules.stencilThickness;
    if (board.rules.pasteAreaRatio != 0.66) j["rules"]["paste_area_ratio"] = board.rules.pasteAreaRatio;
    if (board.rules.pasteAspectRatio != 1.5) j["rules"]["paste_aspect_ratio"] = board.rules.pasteAspectRatio;
    if (board.rules.maskToCopper > 0) j["rules"]["mask_to_copper"] = board.rules.maskToCopper;
    if (board.rules.maskBridgesInParts) j["rules"]["mask_bridges_in_parts"] = true;
    if (board.rules.maskBridge != fromMm(0.1)) j["rules"]["mask_bridge"] = board.rules.maskBridge;
    if (std::any_of(board.rules.layerUse.begin(), board.rules.layerUse.end(), [](LayerUse use) { return use != LayerUse::Any; })) {
        j["rules"]["layer_use"] = json::array();
        for (LayerUse use : board.rules.layerUse) {
            j["rules"]["layer_use"].push_back(use == LayerUse::Horizontal ? "horizontal" : use == LayerUse::Vertical ? "vertical" : use == LayerUse::Power ? "power" : use == LayerUse::Plane ? "plane" : "any");
        }
    }
    if (!board.rules.customRules.empty()) j["rules"]["custom"] = board.rules.customRules;
    if (board.rules.minConnection > 0) j["rules"]["min_connection"] = board.rules.minConnection;
    if (board.rules.minSpokes != Rules().minSpokes) j["rules"]["min_spokes"] = board.rules.minSpokes;
    if (board.rules.minTextHeight != Rules().minTextHeight) j["rules"]["min_text_height"] = board.rules.minTextHeight;
    if (board.rules.minTextPen != Rules().minTextPen) j["rules"]["min_text_pen"] = board.rules.minTextPen;
    if (!board.rules.excluded.empty()) {
        j["rules"]["excluded"] = json::array();
        for (const Rules::Excluded& excluded : board.rules.excluded) {
            j["rules"]["excluded"].push_back({{"type", excluded.type}, {"at", point(excluded.at)}});
            if (!excluded.sheet.empty()) j["rules"]["excluded"].back()["sheet"] = excluded.sheet;
        }
    }
    if (!board.rules.severity.empty()) {
        json severity = json::object();
        for (const auto& [type, weight] : board.rules.severity) {
            severity[type] = severityName(weight);
        }
        j["rules"]["severity"] = severity;
    }
    for (const auto& [pair, weight] : board.rules.pinPairs) j["rules"]["pin_pairs"].push_back({pair.first, pair.second, severityName(weight)});
    for (const core::PartClass& one : board.rules.partClasses) {
        json entry = {{"name", one.name}};
        for (const auto& [key, text] : {std::pair<const char*, const std::string*>{"references", &one.references}, {"footprint", &one.footprint}, {"side", &one.side}, {"rotation", &one.rotation}, {"sheet", &one.sheet}, {"field", &one.field}, {"condition", &one.condition}}) {
            if (!text->empty()) entry[key] = *text;
        }
        j["rules"]["part_classes"].push_back(entry);
    }
    for (const core::TuningProfile& one : board.rules.tuningProfiles) {
        json entry = {{"name", one.name}, {"layers", json::array()}};
        if (one.impedance > 0) entry["impedance"] = one.impedance;
        if (one.pair) entry["pair"] = true;
        if (one.viaDelay > 0) entry["via_ps_per_mm"] = one.viaDelay;
        if (one.bridgeDelay > 0) entry["bridge_ps_per_mm"] = one.bridgeDelay;
        for (const auto& layer : one.layers) {
            json there = {{"layer", board.layerName(layer.layer)}};
            if (layer.width > 0) there["width"] = layer.width;
            if (layer.gap > 0) there["gap"] = layer.gap;
            if (layer.delay > 0) there["ps_per_mm"] = layer.delay;
            entry["layers"].push_back(there);
        }
        for (const auto& via : one.vias) entry["vias"].push_back({{"from", board.layerName(via.from)}, {"to", board.layerName(via.to)}, {"ps", via.delay}});
        j["rules"]["tuning_profiles"].push_back(entry);
    }
    for (const core::NetChain& one : board.rules.netChains) {
        json entry = {{"name", one.name}, {"nets", one.nets}};
        for (const auto& [key, text] : {std::pair<const char*, const std::string*>{"kind", &one.kind}, {"net_class", &one.netClass}, {"from", &one.from}, {"to", &one.to}}) if (!text->empty()) entry[key] = *text;
        j["rules"]["net_chains"].push_back(entry);
    }
    if (board.rules.sheetsAreClasses) j["rules"]["sheets_are_part_classes"] = true;
    if (!board.jobs.empty()) j["jobs"] = jobsJson(board.jobs);
    j["nets"] = json::array();
    for (std::size_t i = 1; i < board.nets.size(); ++i) {
        json net = {{"name", board.nets[i].name}};
        if (board.nets[i].trackWidth > 0) net["track_width"] = board.nets[i].trackWidth;
        if (!board.nets[i].netClass.empty()) net["class"] = board.nets[i].netClass;
        j["nets"].push_back(net);
    }
    j["footprints"] = json::array();
    ModelTable table;
    for (const Footprint& footprint : board.footprints) j["footprints"].push_back(footprintJson(footprint, &board, &table));
    j["tracks"] = json::array();
    for (const Track& track : board.tracks) {
        j["tracks"].push_back({{"net", board.nets[track.net].name}, {"layer", board.layerName(track.layer)},
                               {"from", point(track.a)}, {"to", point(track.b)}, {"width", track.width}});
        if (track.bow != 0) j["tracks"].back()["bow"] = track.bow;   // an arc
        if (track.net == 0) j["tracks"].back()["drawing"] = track.drawing;
        if (track.id > 0) j["tracks"].back()["id"] = track.id;
        if (track.teardrop) j["tracks"].back()["teardrop"] = true;
        if (track.locked) j["tracks"].back()["locked"] = true;
        if (track.group != 0) j["tracks"].back()["group"] = track.group;
    }
    j["vias"] = json::array();
    for (const Via& via : board.vias) {
        j["vias"].push_back({{"net", board.nets[via.net].name}, {"at", point(via.position)},
                             {"diameter", via.diameter}, {"drill", via.drill}});
        if (via.locked) j["vias"].back()["locked"] = true;
        if (via.group != 0) j["vias"].back()["group"] = via.group;
        if (via.id > 0) j["vias"].back()["id"] = via.id;
        if (!via.stitching.empty()) j["vias"].back()["stitching"] = via.stitching;
        if (via.innerWhereUsed) j["vias"].back()["inner_where_used"] = true;
        for (const auto& [layer, size] : via.sizes) j["vias"].back()["sizes"][formLayerName(layer)] = size;
        if (via.backDrill > 0) j["vias"].back()["back_drill"] = {{"diameter", via.backDrill}, {"from_back", via.backDrillFromBack}, {"to", board.layerName(via.backDrillTo)}};
        if (!viaIsThrough(board, via)) {
            j["vias"].back()["layers"] = {board.layerName(viaFirstLayer(board, via)), board.layerName(viaLastLayer(board, via))};
        }
    }
    if (!board.schematic.empty() || !board.schematic.busAliases.empty()) {
        j["schematic"] = schematicJson(board.schematic);
    }
    // The fill of a zone is not saved: it is worked out again when the board is read.
    if (!board.zones.empty()) {
        j["zones"] = json::array();
        for (const Zone& zone : board.zones) {
            json entry = {{"net", zone.net > 0 ? board.nets[zone.net].name : std::string()}, {"layer", board.layerName(zone.layer)},
                          {"min_width", zone.minWidth}, {"outline", json::array()}};
            if (zone.padConnection != Zone::PadConnection::Solid) {
                entry["pads"] = zone.padConnection == Zone::PadConnection::Thermal ? "thermal" : "none";
                entry["thermal_gap"] = zone.thermalGap;
                entry["spoke_width"] = zone.spokeWidth;
            }
            for (Point p : zone.outline) entry["outline"].push_back(point(p));
            if (zone.keepIslands) entry["keep_islands"] = true;
            if (zone.solid) entry["solid"] = true;
            if (zone.group != 0) entry["group"] = zone.group;
            if (!zone.name.empty()) entry["name"] = zone.name;
            if (zone.clearance > 0) entry["clearance"] = zone.clearance;
            if (zone.priority != 0) entry["priority"] = zone.priority;
            if (zone.hatched) {
                entry["hatched"] = true;
                entry["hatch_width"] = zone.hatchWidth;
                entry["hatch_gap"] = zone.hatchGap;
                if (zone.hatchAngle != 0) entry["hatch_angle"] = zone.hatchAngle;
            }
            if (zone.thieving) {
                entry["thieving"] = true;
                entry["hatch_gap"] = zone.hatchGap;
            }
            if (zone.edgeClearance > 0) entry["edge_clearance"] = zone.edgeClearance;
            j["zones"].push_back(entry);
        }
    }
    if (!board.drawings.empty()) {
        j["drawings"] = graphicsJson(board.drawings);
    }
    // Dimensions that follow what they measure: which group of drawings, and what each end holds on to.
    for (const LayerDimension& dimension : board.layerDimensions) {
        const auto end = [](const DimensionEnd& e) {
            json out = {{"at", point(e.at)}};
            if (!e.footprint.empty()) {
                out["footprint"] = e.footprint;
                out["local"] = point(e.local);
            } else if (e.via > 0) {
                out["via"] = e.via;
            } else if (e.track > 0) {
                out["track"] = e.track;
                out["along"] = e.along;
            } else if (e.drawing > 0) {
                out["drawing"] = e.drawing;
                out["side"] = e.side;
                out["along"] = e.along;
            } else if (e.outline >= 0) {
                out["outline"] = e.outline;
                if (e.cutout >= 0) out["cutout"] = e.cutout;
                if (e.corners > 0) out["corners"] = e.corners;
            }
            return out;
        };
        j["layer_dimensions"].push_back({{"group", dimension.group}, {"offset", dimension.offset}, {"size", dimension.textSize},
                                         {"a", end(dimension.a)}, {"b", end(dimension.b)}});
    }
    for (const Barcode& code : board.barcodes) {
        json entry = {{"group", code.group}, {"kind", barcodeKindName(code.kind)}, {"text", code.text}, {"drawn", code.drawn}, {"width", code.width}, {"layer", drawLayerName(code.layer, code.back)}};
        if (code.kind == Barcode::Kind::Qr) entry["error_level"] = code.errorLevel;
        if (code.kind == Barcode::Kind::Code128 || code.kind == Barcode::Kind::Code39) entry["height"] = code.height;
        if (code.inverted) entry["inverted"] = true;
        if (code.showText) entry["text_size"] = code.textSize;
        j["barcodes"].push_back(entry);
    }
    for (const Board::LengthGroup& group : board.lengthGroups) {
        json entry = {{"name", group.name}, {"nets", group.nets}, {"tolerance", group.tolerance}};
        if (group.target > 0) entry["target"] = group.target;
        if (group.byDelay) {
            entry["by_delay"] = true;
            entry["delay_tolerance"] = group.delayTolerance;
            if (group.delayTarget > 0) entry["delay_target"] = group.delayTarget;
        }
        if (group.throughParts) entry["through_parts"] = true;
        j["length_groups"].push_back(entry);
    }
    for (const Board::Stitching& how : board.stitchings) {
        json entry = {{"name", how.name}, {"net", how.net}, {"pitch", how.pitch}};
        if (how.diameter > 0) entry["diameter"] = how.diameter;
        if (how.drill > 0) entry["drill"] = how.drill;
        if (how.pattern != Board::Stitching::Pattern::Staggered) entry["pattern"] = how.pattern == Board::Stitching::Pattern::Grid ? "grid" : "random";
        if (!how.guarded.empty()) entry["guarded"] = how.guarded;
        if (how.gap > 0) entry["gap"] = how.gap;
        if (!how.area.empty()) {
            entry["area"] = json::array();
            for (Point p : how.area) entry["area"].push_back(point(p));
        }
        j["stitchings"].push_back(entry);
    }
    if (board.teardrops) j["teardrops"] = true;
    if (!board.groupParents.empty()) {
        j["group_parents"] = json::array();
        for (const auto& [child, parent] : board.groupParents) j["group_parents"].push_back({child, parent});
    }
    if (!board.variants.empty()) {
        j["variants"] = json::array();
    }
    if (!board.placementOffsets.empty()) {
        json offsets = json::object();
        for (const auto& [key, offset] : board.placementOffsets) offsets[key] = json::array({offset.x, offset.y});
        j["placement_offsets"] = offsets;
    }
    if (!board.placementRotations.empty()) {
        j["placement_rotations"] = board.placementRotations;
    }
    if (!board.rails.empty()) {
        j["power_rails"] = json::array();
        for (const PowerRail& rail : board.rails) {
            json entry = {{"net", rail.net}, {"voltage", rail.voltage}, {"return", rail.returnNet}, {"sources", rail.sources}, {"loads", json::array()}};
            for (const PowerRail::Load& load : rail.loads) entry["loads"].push_back({{"at", load.at}, {"amperes", load.amperes}});
            j["power_rails"].push_back(entry);
        }
    }
    for (const auto& [reference, heat] : board.partHeat) {
        j["part_heat"][reference] = {{"watts", heat.watts}, {"theta_jb", heat.thetaJB}, {"limit", heat.limit}};
    }
    if (!(board.cooling == BoardCooling{})) j["cooling"] = {{"ambient", board.cooling.ambient}, {"air_speed", board.cooling.airSpeed}};
    if (!board.offers.empty()) {
        j["offers"] = json::array();
        for (const Offer& offer : board.offers) {
            json entry = {{"mpn", offer.mpn}, {"supplier", offer.supplier}, {"currency", offer.currency}};
            if (!offer.sku.empty()) entry["sku"] = offer.sku;
            if (!offer.url.empty()) entry["url"] = offer.url;
            if (!offer.fetched.empty()) entry["fetched"] = offer.fetched;
            if (offer.stock >= 0) entry["stock"] = offer.stock;
            if (offer.minimum != 1) entry["minimum"] = offer.minimum;
            if (offer.multiple != 1) entry["multiple"] = offer.multiple;
            entry["breaks"] = json::array();
            for (const PriceBreak& price : offer.breaks) entry["breaks"].push_back({price.quantity, price.unitPrice});
            j["offers"].push_back(entry);
        }
    }
    if (!board.variants.empty()) {
        for (const Board::Variant& variant : board.variants) {
            j["variants"].push_back({{"name", variant.name}, {"not_placed", variant.notPlaced}, {"values", variant.values}});
            if (!variant.fields.empty()) j["variants"].back()["fields"] = variant.fields;
        }
        if (!board.shownVariant.empty()) j["shown_variant"] = board.shownVariant;
    }
    if (!board.cutouts.empty()) {
        j["cutouts"] = json::array();
        for (const std::vector<Point>& cutout : board.cutouts) {
            json corners = json::array();
            for (Point p : cutout) corners.push_back(point(p));
            j["cutouts"].push_back(corners);
        }
    }
    if (!board.ruleAreas.empty()) {
        j["rule_areas"] = json::array();
        for (const RuleArea& area : board.ruleAreas) {
            json entry = {{"name", area.name}, {"layer", area.layer < 0 ? std::string("all") : board.layerName(area.layer)},
                          {"clearance", area.clearance}, {"min_track_width", area.minTrackWidth}, {"outline", json::array()}};
            for (Point p : area.outline) entry["outline"].push_back(point(p));
            if (area.trackWidth > 0) entry["track_width"] = area.trackWidth;
            if (area.viaDiameter > 0) entry["via_diameter"] = area.viaDiameter;
            if (area.viaDrill > 0) entry["via_drill"] = area.viaDrill;
            if (area.group != 0) entry["group"] = area.group;
            j["rule_areas"].push_back(entry);
        }
    }
    if (!board.keepouts.empty()) {
        j["keepouts"] = json::array();
        for (const Keepout& keepout : board.keepouts) {
            json entry = {{"layer", keepout.layer < 0 ? std::string("all") : board.layerName(keepout.layer)}, {"outline", json::array()}};
            for (Point p : keepout.outline) entry["outline"].push_back(point(p));
            if (!keepout.copper) entry["copper"] = false;
            if (keepout.parts) entry["parts"] = true;
            if (!keepout.tracks) entry["tracks"] = false;
            if (!keepout.vias) entry["vias"] = false;
            if (keepout.group != 0) entry["group"] = keepout.group;
            j["keepouts"].push_back(entry);
        }
    }
    if (!board.parts.empty()) {
        j["mechanical"] = json::array();
        for (const MechPart& part : board.parts) j["mechanical"].push_back(partJson(part));
    }
    if (!board.dimensions.empty()) {
        j["dimensions"] = json::array();
        for (const Dimension& dimension : board.dimensions) {
            j["dimensions"].push_back({{"name", dimension.name}, {"axis", std::string(1, dimension.axis)},
                                       {"from", anchorJson(dimension.from)}, {"to", anchorJson(dimension.to)}});
            if (dimension.held) j["dimensions"].back()["held"] = dimension.value;
        }
    }
    std::string text = j.dump(1);
    if (!table.models.empty()) {
        // The models go last, one long line each, so the rest of the file stays readable.
        text.erase(text.rfind('}'));
        while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
        text += ",\n \"models\": {";
        bool first = true;
        for (const auto& [name, mesh] : table.models) {
            text += (first ? "\n  " : ",\n  ") + ModelTable::line(name, *mesh);
            first = false;
        }
        text += "\n }\n}";
    }
    return text + "\n";
}

Board readBoard(const std::string& text) {
    try {
        const json j = parsed(text);
        if (j.value("format", "") != "ctrlboard") {
            throw std::runtime_error("This is not a ctrlEDA board file");
        }
        if (j.value("version", 0) > kFormatVersion) {
            throw std::runtime_error("The file was made by a newer ctrlEDA");
        }
        Board board;
        ModelTable table;
        table.read(j);
        board.name = j.value("name", "");
        board.copperLayers = j.value("copper_layers", 2);
        if (j.contains("grid_origin") && j["grid_origin"].is_array() && j["grid_origin"].size() == 2) {
            board.gridOrigin = {j["grid_origin"][0].get<Coord>(), j["grid_origin"][1].get<Coord>()};
        }
        board.thickness = j.value("thickness", board.thickness);
        if (j.contains("signal_frequency") && j["signal_frequency"].is_number()) board.signalFrequency = std::clamp(j["signal_frequency"].get<double>(), 0.0, 1e12);
        {
            // A build that does not fit the board (written by hand, or for another number of layers) is left out.
            std::vector<Board::StackLayer> stack;
            for (const json& entry : j.value("stackup", json::array())) {
                if (!entry.is_object() || !entry.value("thickness", json()).is_number_integer()) continue;
                Board::StackLayer layer;
                layer.copper = entry.value("copper", json(false)).is_boolean() && entry.value("copper", false);
                layer.name = entry.value("name", json("")).is_string() ? entry.value("name", std::string()) : std::string();
                layer.thickness = entry["thickness"].get<Coord>();
                layer.epsilon = entry.value("epsilon", json(0)).is_number() ? entry.value("epsilon", 0.0) : 0.0;
                const auto number = [&](const char* key, double most) { return entry.contains(key) && entry[key].is_number() ? std::clamp(entry[key].get<double>(), 0.0, most) : 0.0; };
                if (!layer.copper) layer.loss = number("loss_tangent", 1), layer.measuredAt = number("measured_at", 1e12);
                stack.push_back(layer);
            }
            if (!stack.empty() && stackupProblem(stack, board.copperLayers).empty()) setStackup(board, stack);  // the thickness is their sum
        }
        if (board.copperLayers < 1 || board.copperLayers > 32) {
            throw std::runtime_error("A board has 1 to 32 copper layers");
        }
        for (const json& p : j.value("outline", json::array())) board.outline.push_back(toPoint(p));
        if (j.value("outline_preset", false)) board.presetOutline = board.outline;
        if (j.contains("rules")) {
            const json& r = j["rules"];
            Rules& rules = board.rules;
            rules.clearance = r.value("clearance", rules.clearance);
            rules.trackWidth = r.value("track_width", rules.trackWidth);
            rules.viaDiameter = r.value("via_diameter", rules.viaDiameter);
            rules.viaDrill = r.value("via_drill", rules.viaDrill);
            rules.edgeClearance = r.value("edge_clearance", rules.edgeClearance);
            rules.minTrackWidth = r.value("min_track_width", rules.minTrackWidth);
            rules.minViaDrill = r.value("min_via_drill", rules.minViaDrill);
            // A file from before holes had a rule of their own: they kept the distance of the board edge.
            rules.holeClearance = r.value("hole_clearance", rules.edgeClearance);
            rules.minViaDiameter = r.value("min_via_diameter", rules.minViaDiameter);
            rules.minAnnularRing = r.value("min_annular_ring", rules.minAnnularRing);
            rules.minHole = r.value("min_hole", rules.minHole);
            rules.holeToHole = r.value("hole_to_hole", rules.holeToHole);
            rules.silkClearance = r.value("silk_clearance", rules.silkClearance);
            rules.courtyardClearance = r.value("courtyard_clearance", rules.courtyardClearance);
            rules.diffPairSkew = r.value("diff_pair_skew", rules.diffPairSkew);
            rules.diffPairGap = r.value("diff_pair_gap", json(0)).is_number_integer() ? std::max<Coord>(0, r.value("diff_pair_gap", Coord{0})) : 0;
            rules.pairWidth = std::max<Coord>(0, r.value("pair_width", Coord{0}));
            rules.pairGap = std::max<Coord>(0, r.value("pair_gap", Coord{0}));
            rules.neckWidth = r.value("neck_width", json(0)).is_number_integer() ? std::max<Coord>(0, r.value("neck_width", Coord{0})) : 0;
            rules.neckLength = r.value("neck_length", json(0)).is_number_integer() ? std::max<Coord>(0, r.value("neck_length", Coord{0})) : 0;
            rules.diffPairUncoupled = r.value("diff_pair_uncoupled", json(0)).is_number_integer() ? std::max<Coord>(0, r.value("diff_pair_uncoupled", Coord{0})) : 0;
            rules.viasCovered = r.value("vias_covered", true);
            if (r.value("micro_via_diameter", json(0)).is_number_integer() && r.value("micro_via_drill", json(0)).is_number_integer()) {
                const Coord diameter = r.value("micro_via_diameter", Coord{0}), drill = r.value("micro_via_drill", Coord{0});
                if (drill > 0 && diameter > drill) {
                    rules.microViaDiameter = diameter;
                    rules.microViaDrill = drill;
                }
            }
            // Blind and buried vias the maker drills: pairs of copper layers within the board, first before last.
            for (const json& span : r.value("via_spans", json::array())) {
                if (!span.is_array() || span.size() != 2 || !span[0].is_number_integer() || !span[1].is_number_integer()) continue;
                int first = span[0].get<int>(), last = span[1].get<int>();
                if (first > last) std::swap(first, last);
                if (first < 0 || last >= board.copperLayers || first == last) continue;
                if (std::find(rules.viaSpans.begin(), rules.viaSpans.end(), std::pair{first, last}) == rules.viaSpans.end()) rules.viaSpans.push_back({first, last});
            }
            for (const json& entry : r.value("pair_clearances", json::array())) {
                if (!entry.is_object()) continue;
                const PairClearance rule{entry.value("a", ""), entry.value("b", ""), entry.value("clearance", Coord{0})};
                if (!rule.a.empty() && !rule.b.empty() && rule.clearance > 0) rules.pairClearances.push_back(rule);
            }
            for (const json& entry : r.value("classes", json::array())) {
                NetClass netClass;
                netClass.name = entry.value("name", "");
                netClass.patterns = entry.value("nets", std::vector<std::string>{});
                netClass.clearance = entry.value("clearance", Coord{0});
                netClass.trackWidth = entry.value("track_width", Coord{0});
                netClass.viaDiameter = entry.value("via_diameter", Coord{0});
                netClass.viaDrill = entry.value("via_drill", Coord{0});
                netClass.impedance = entry.value("impedance", json(0)).is_number() ? std::max(0.0, entry.value("impedance", 0.0)) : 0.0;
                netClass.diffImpedance = entry.value("diff_impedance", json(0)).is_number() ? std::max(0.0, entry.value("diff_impedance", 0.0)) : 0.0;
                netClass.coplanarGap = entry.value("coplanar_gap", json(0)).is_number_integer() ? std::max<Coord>(0, entry.value("coplanar_gap", Coord{0})) : 0;
                netClass.pairWidth = std::max<Coord>(0, entry.value("pair_width", Coord{0}));
                netClass.pairGap = std::max<Coord>(0, entry.value("pair_gap", Coord{0}));
                netClass.tuningProfile = entry.value("tuning_profile", std::string());
                rules.classes.push_back(netClass);
            }
            rules.maskExpansion = r.value("mask_expansion", rules.maskExpansion);
            rules.pasteShrink = r.value("paste_shrink", Coord{0});
            rules.stencilThickness = r.value("stencil_thickness", rules.stencilThickness);
            rules.pasteAreaRatio = r.value("paste_area_ratio", rules.pasteAreaRatio);
            rules.pasteAspectRatio = r.value("paste_aspect_ratio", rules.pasteAspectRatio);
            rules.maskBridge = r.value("mask_bridge", rules.maskBridge);
            rules.maskToCopper = std::max<Coord>(0, r.value("mask_to_copper", Coord{0}));
            rules.maskBridgesInParts = r.value("mask_bridges_in_parts", false);
            for (const json& entry : r.value("layer_use", json::array())) {
                const std::string use = entry.is_string() ? entry.get<std::string>() : std::string();
                rules.layerUse.push_back(use == "horizontal" ? LayerUse::Horizontal : use == "vertical" ? LayerUse::Vertical : use == "power" ? LayerUse::Power : use == "plane" ? LayerUse::Plane : LayerUse::Any);
            }
            try {
                core::setCustomRules(rules, r.value("custom", std::string()));
            } catch (const std::exception&) {
                rules.customRules = r.value("custom", std::string());  // of a newer version: kept as they are, the rule check says so
            }
            rules.minConnection = std::max<Coord>(0, r.value("min_connection", Coord{0}));
            rules.minSpokes = std::clamp(r.value("min_spokes", rules.minSpokes), 0, 4);
            rules.minTextHeight = std::max<Coord>(0, r.value("min_text_height", rules.minTextHeight));
            rules.minTextPen = std::max<Coord>(0, r.value("min_text_pen", rules.minTextPen));
            for (const json& entry : r.value("excluded", json::array())) {
                if (entry.contains("type") && entry.contains("at")) rules.excluded.push_back({entry["type"].get<std::string>(), toPoint(entry["at"]), entry.value("sheet", std::string())});
            }
            for (const json& entry : r.value("part_classes", json::array())) {
                if (!entry.is_object()) continue;
                const auto of = [&](const char* key) { return entry.value(key, std::string()); };
                rules.partClasses.push_back({of("name"), of("references"), of("footprint"), of("side"), of("rotation"), of("sheet"), of("field"), of("condition")});
            }
            for (const json& entry : r.value("tuning_profiles", json::array())) {
                if (!entry.is_object()) continue;
                core::TuningProfile one;
                const auto positive = [](const json& from, const char* key) { return from.contains(key) && from[key].is_number() ? std::max(0.0, from[key].get<double>()) : 0.0; };
                one.name = entry.value("name", std::string()), one.impedance = positive(entry, "impedance"), one.pair = entry.value("pair", false);
                one.viaDelay = positive(entry, "via_ps_per_mm"), one.bridgeDelay = positive(entry, "bridge_ps_per_mm");
                for (const json& layer : entry.value("layers", json::array())) {
                    const int index = board.findLayer(layer.value("layer", std::string()));
                    if (index >= 0) one.layers.push_back({index, std::max<Coord>(0, layer.value("width", Coord{0})), std::max<Coord>(0, layer.value("gap", Coord{0})), positive(layer, "ps_per_mm")});
                }
                for (const json& via : entry.value("vias", json::array())) {
                    const int from = board.findLayer(via.value("from", std::string())), to = board.findLayer(via.value("to", std::string()));
                    if (from >= 0 && to >= 0) one.vias.push_back({from, to, positive(via, "ps")});
                }
                rules.tuningProfiles.push_back(std::move(one));
            }
            for (const json& entry : r.value("net_chains", json::array())) {
                if (!entry.is_object()) continue;
                const auto of = [&](const char* key) { return entry.value(key, std::string()); };
                rules.netChains.push_back({of("name"), of("kind"), of("net_class"), entry.value("nets", std::vector<std::string>{}), of("from"), of("to")});
            }
            rules.sheetsAreClasses = r.value("sheets_are_part_classes", false);
            for (const json& pair : r.value("pin_pairs", json::array())) {
                if (!pair.is_array() || pair.size() != 3 || !pair[0].is_string() || !pair[1].is_string() || !pair[2].is_string()) continue;
                core::setPinPairWeight(rules.pinPairs, core::pinTypeFromName(pair[0].get<std::string>()), core::pinTypeFromName(pair[1].get<std::string>()), parseSeverity(pair[2].get<std::string>()));
            }
            if (r.contains("severity") && r["severity"].is_object()) {
                for (const auto& [type, weight] : r["severity"].items()) {
                    if (weight.is_string()) rules.severity[type] = parseSeverity(weight.get<std::string>());
                }
            }
        }
        for (const json& net : j.value("nets", json::array())) {
            const int index = board.addNet(net.at("name").get<std::string>());
            board.nets[index].trackWidth = net.value("track_width", Coord{0});
            board.nets[index].netClass = net.value("class", std::string());
        }
        for (const json& footprint : j.value("footprints", json::array())) {
            board.footprints.push_back(footprintFrom(footprint, &board, &table));
        }
        for (const json& t : j.value("tracks", json::array())) {
            Track track;
            track.net = t.contains("net") && !t["net"].get<std::string>().empty() ? board.addNet(t["net"].get<std::string>()) : 0;
            track.layer = board.findLayer(t.at("layer").get<std::string>());
            if (track.layer < 0) {
                throw std::runtime_error("Unknown layer: " + t.at("layer").get<std::string>());
            }
            track.a = toPoint(t.at("from"));
            track.b = toPoint(t.at("to"));
            track.width = t.at("width").get<Coord>();
            track.bow = t.value("bow", json(0)).is_number() ? t.value("bow", Coord(0)) : 0;
            track.id = t.value("id", json(0)).is_number_integer() ? std::max(0, t.value("id", 0)) : 0;
            // Files from before it was told: copper of no net was a drawing.
            track.drawing = track.net == 0 && t.value("drawing", true);
            track.teardrop = t.value("teardrop", false);
            track.locked = t.value("locked", false);
            track.group = t.value("group", json(0)).is_number_integer() ? t.value("group", 0) : 0;
            board.tracks.push_back(track);
        }
        for (const json& v : j.value("vias", json::array())) {
            Via via;
            via.net = v.contains("net") && !v["net"].get<std::string>().empty() ? board.addNet(v["net"].get<std::string>()) : 0;
            via.position = toPoint(v.at("at"));
            via.diameter = v.at("diameter").get<Coord>();
            via.drill = v.at("drill").get<Coord>();
            via.locked = v.value("locked", false);
            via.group = v.value("group", json(0)).is_number_integer() ? v.value("group", 0) : 0;
            via.id = v.value("id", json(0)).is_number_integer() ? std::max(0, v.value("id", 0)) : 0;
            if (v.contains("layers") && v["layers"].is_array() && v["layers"].size() == 2 && v["layers"][0].is_string() && v["layers"][1].is_string()) {
                // The layers a blind or buried via joins; what does not fit the board stays a through via.
                const int from = board.findLayer(v["layers"][0].get<std::string>()), to = board.findLayer(v["layers"][1].get<std::string>());
                if (from >= 0 && to >= 0 && from != to && from < board.copperLayers && to < board.copperLayers) setViaLayers(board, via, from, to);
            }
            if (v.value("stitching", json("")).is_string()) via.stitching = v.value("stitching", std::string{});
            via.innerWhereUsed = v.value("inner_where_used", false);
            if (v.contains("sizes") && v["sizes"].is_object()) {
                for (const auto& [key, size] : v["sizes"].items()) if (const std::optional<int> layer = formLayerOf(key); layer && size.is_number()) via.sizes[*layer] = std::max<Coord>(0, size.get<Coord>());
            }
            if (v.contains("back_drill") && v["back_drill"].is_object()) {
                const json& back = v["back_drill"];
                const int to = back.value("to", json("")).is_string() ? board.findLayer(back.value("to", std::string{})) : -1;
                if (to >= 0 && to < board.copperLayers && back.value("diameter", json(0)).is_number_integer() && back.value("diameter", Coord{0}) > 0) {
                    via.backDrill = back.value("diameter", Coord{0});
                    via.backDrillFromBack = back.value("from_back", json(true)).is_boolean() ? back.value("from_back", true) : true;
                    via.backDrillTo = to;
                }
            }
            board.vias.push_back(via);
        }
        for (const json& z : j.value("zones", json::array())) {
            Zone zone;
            const std::string zoneNet = z.at("net").get<std::string>();
            zone.net = zoneNet.empty() ? 0 : board.addNet(zoneNet);  // copper of no net: a shape drawn for its own sake
            zone.layer = board.findLayer(z.at("layer").get<std::string>());
            if (zone.layer < 0) {
                throw std::runtime_error("Unknown layer: " + z.at("layer").get<std::string>());
            }
            zone.minWidth = z.value("min_width", zone.minWidth);
            const std::string pads = z.value("pads", std::string("solid"));
            zone.padConnection = pads == "thermal" ? Zone::PadConnection::Thermal : pads == "none" ? Zone::PadConnection::None : Zone::PadConnection::Solid;
            zone.thermalGap = z.value("thermal_gap", zone.thermalGap);
            zone.spokeWidth = z.value("spoke_width", zone.spokeWidth);
            zone.keepIslands = z.value("keep_islands", false);
            zone.solid = z.value("solid", json(false)).is_boolean() && z.value("solid", false);
            for (const json& p : z.value("outline", json::array())) zone.outline.push_back(toPoint(p));
            zone.group = z.value("group", json(0)).is_number_integer() ? z.value("group", 0) : 0;
            zone.name = z.value("name", json("")).is_string() ? z.value("name", std::string()) : std::string();
            zone.clearance = z.value("clearance", json(0)).is_number_integer() ? std::max<Coord>(0, z.value("clearance", Coord{0})) : 0;
            zone.priority = z.value("priority", json(0)).is_number_integer() ? z.value("priority", 0) : 0;
            zone.hatched = z.value("hatched", json(false)).is_boolean() && z.value("hatched", false);
            zone.thieving = z.value("thieving", json(false)).is_boolean() && z.value("thieving", false);
            if (z.value("hatch_width", json(0)).is_number_integer() && z.value("hatch_width", Coord{0}) > 0) zone.hatchWidth = z.value("hatch_width", Coord{0});
            if (z.value("hatch_gap", json(0)).is_number_integer() && z.value("hatch_gap", Coord{0}) > 0) zone.hatchGap = z.value("hatch_gap", Coord{0});
            if (z.value("hatch_angle", json(0)).is_number()) zone.hatchAngle = std::fmod(z.value("hatch_angle", 0.0), 360.0);
            if (z.value("edge_clearance", json(0)).is_number_integer()) zone.edgeClearance = std::max<Coord>(0, z.value("edge_clearance", Coord{0}));
            board.zones.push_back(zone);
        }
        if (j.contains("drawings")) {
            board.drawings = graphicsFrom(j["drawings"]);
        }
        for (const json& entry : j.value("layer_dimensions", json::array())) {
            if (!entry.is_object() || !entry.contains("a") || !entry.contains("b")) continue;
            const auto whole = [](const json& e) {
                const auto pair = [](const json& p) { return p.is_array() && p.size() == 2 && p[0].is_number_integer() && p[1].is_number_integer(); };
                return e.is_object() && e.contains("at") && pair(e["at"]) && (!e.contains("footprint") || (e["footprint"].is_string() && e.contains("local") && pair(e["local"]))) &&
                       (!e.contains("outline") || e["outline"].is_number_integer());
            };
            if (!whole(entry["a"]) || !whole(entry["b"]) || !entry.value("group", json(0)).is_number_integer() ||
                !entry.value("offset", json(0)).is_number_integer() || !entry.value("size", json(1)).is_number_integer()) {
                continue;  // written by hand and not whole: the drawings stay, they only do not follow
            }
            const auto end = [](const json& e) {
                DimensionEnd out;
                out.at = toPoint(e.at("at"));
                out.footprint = e.value("footprint", std::string());
                if (!out.footprint.empty()) out.local = toPoint(e.at("local"));
                else if (e.value("via", json(0)).is_number_integer() && e.value("via", 0) > 0) out.via = e.value("via", 0);
                else if (e.value("track", json(0)).is_number_integer() && e.value("track", 0) > 0) {
                    out.track = e.value("track", 0);
                    out.along = e.value("along", json(0.0)).is_number() ? std::clamp(e.value("along", 0.0), 0.0, 1.0) : 0.0;
                } else if (e.value("drawing", json(0)).is_number_integer() && e.value("drawing", 0) > 0) {
                    out.drawing = e.value("drawing", 0);
                    out.side = e.value("side", json(0)).is_number_integer() ? e.value("side", 0) : 0;
                    out.along = e.value("along", json(0.0)).is_number() ? std::clamp(e.value("along", 0.0), 0.0, 1.0) : 0.0;
                } else {
                    out.outline = e.value("outline", -1);
                    out.cutout = e.value("cutout", json(-1)).is_number_integer() ? e.value("cutout", -1) : -1;
                    out.corners = e.value("corners", json(0)).is_number_integer() ? e.value("corners", 0) : 0;
                }
                return out;
            };
            LayerDimension dimension;
            dimension.group = entry.value("group", 0);
            dimension.offset = entry.value("offset", Coord{0});
            dimension.textSize = entry.value("size", Coord{1'000'000});
            dimension.a = end(entry["a"]);
            dimension.b = end(entry["b"]);
            for (const FootprintGraphic& drawing : board.drawings) {
                if (drawing.group == dimension.group) {
                    dimension.layer = drawing.layer;
                    dimension.back = drawing.back;
                    break;
                }
            }
            if (dimension.group > 0 && dimension.textSize > 0) board.layerDimensions.push_back(dimension);
        }
        for (const json& entry : j.value("barcodes", json::array())) {
            Barcode code;
            if (!entry.is_object() || !entry.value("group", json()).is_number_integer() || !entry.value("text", json()).is_string() || !entry.value("kind", json()).is_string()) continue;
            if (!barcodeKindNamed(entry["kind"].get<std::string>(), code.kind)) continue;
            code.group = entry["group"].get<int>();
            code.text = entry["text"].get<std::string>();
            if (entry.value("drawn", json()).is_string()) code.drawn = entry["drawn"].get<std::string>();
            const auto size = [&](const char* key, Coord& into) {
                if (entry.value(key, json(0)).is_number_integer() && entry.value(key, Coord{0}) > 0) into = entry.value(key, Coord{0});
            };
            size("width", code.width), size("height", code.height), size("text_size", code.textSize);
            code.showText = entry.contains("text_size");
            code.inverted = entry.value("inverted", json(false)).is_boolean() && entry.value("inverted", false);
            if (entry.value("error_level", json(1)).is_number_integer()) code.errorLevel = std::clamp(entry.value("error_level", 1), 0, 3);
            if (entry.value("layer", json()).is_string()) parseDrawLayer(entry["layer"].get<std::string>(), code.layer, code.back);
            if (code.group > 0) board.barcodes.push_back(code);
        }
        for (const json& entry : j.value("length_groups", json::array())) {
            if (!entry.is_object() || !entry.value("name", json()).is_string() || !entry.value("nets", json()).is_array()) continue;
            Board::LengthGroup group;
            group.name = entry["name"].get<std::string>();
            for (const json& net : entry["nets"]) {
                if (net.is_string() && !net.get<std::string>().empty()) group.nets.push_back(net.get<std::string>());
            }
            if (entry.value("tolerance", json(0)).is_number_integer()) group.tolerance = std::max<Coord>(0, entry.value("tolerance", group.tolerance));
            if (entry.value("target", json(0)).is_number_integer()) group.target = std::max<Coord>(0, entry.value("target", Coord{0}));
            group.byDelay = entry.value("by_delay", json(false)).is_boolean() && entry.value("by_delay", false);
            if (entry.value("delay_tolerance", json(0)).is_number()) group.delayTolerance = std::max(0.0, entry.value("delay_tolerance", 1.0));
            if (entry.value("delay_target", json(0)).is_number()) group.delayTarget = std::max(0.0, entry.value("delay_target", 0.0));
            group.throughParts = entry.value("through_parts", json(false)).is_boolean() && entry.value("through_parts", false);
            if (!group.name.empty() && !group.nets.empty() && board.findLengthGroup(group.name) < 0) board.lengthGroups.push_back(group);
        }
        for (const json& entry : j.value("stitchings", json::array())) {
            if (!entry.is_object() || !entry.value("name", json()).is_string() || !entry.value("net", json()).is_string()) continue;
            Board::Stitching how;
            how.name = entry["name"].get<std::string>();
            how.net = entry["net"].get<std::string>();
            const auto size = [&](const char* key, Coord& into) {
                if (entry.value(key, json(0)).is_number_integer() && entry.value(key, Coord{0}) > 0) into = entry.value(key, Coord{0});
            };
            size("pitch", how.pitch);
            size("diameter", how.diameter);
            size("drill", how.drill);
            size("gap", how.gap);
            const std::string pattern = entry.value("pattern", json("")).is_string() ? entry.value("pattern", std::string{}) : std::string{};
            if (pattern == "grid") how.pattern = Board::Stitching::Pattern::Grid;
            if (pattern == "random") how.pattern = Board::Stitching::Pattern::Random;
            for (const json& net : entry.value("guarded", json::array())) if (net.is_string()) how.guarded.push_back(net.get<std::string>());
            for (const json& p : entry.value("area", json::array())) how.area.push_back(toPoint(p));
            if (!how.name.empty() && !how.net.empty()) board.stitchings.push_back(how);
        }
        board.teardrops = j.value("teardrops", false);
        for (const json& link : j.value("group_parents", json::array())) {
            if (link.is_array() && link.size() == 2 && link[0].is_number_integer() && link[1].is_number_integer() && link[0] != link[1]) {
                board.groupParents[link[0].get<int>()] = link[1].get<int>();
            }
        }
        board.shownVariant = j.value("shown_variant", std::string());
        if (j.contains("placement_rotations")) board.placementRotations = j["placement_rotations"].get<std::map<std::string, double>>();
        if (j.contains("placement_offsets") && j["placement_offsets"].is_object()) {
            for (const auto& [key, offset] : j["placement_offsets"].items()) {
                if (offset.is_array() && offset.size() == 2 && offset[0].is_number_integer() && offset[1].is_number_integer()) {
                    board.placementOffsets[key] = {offset[0].get<Coord>(), offset[1].get<Coord>()};
                }
            }
        }
        for (const json& entry : j.value("power_rails", json::array())) {
            PowerRail rail;
            rail.net = entry.value("net", "");
            rail.voltage = entry.value("voltage", 3.3);
            rail.returnNet = entry.value("return", "");
            const json sources = entry.value("sources", json::array()), loads = entry.value("loads", json::array());
            for (const json& source : sources) rail.sources.push_back(source.get<std::string>());
            for (const json& load : loads) rail.loads.push_back({load.value("at", ""), load.value("amperes", 0.0)});
            if (!rail.net.empty()) board.rails.push_back(rail);
        }
        if (j.contains("part_heat")) {
            for (const auto& [reference, entry] : j["part_heat"].items()) {
                board.partHeat[reference] = {entry.value("watts", 0.0), entry.value("theta_jb", 0.0), entry.value("limit", 0.0)};
            }
        }
        if (j.contains("cooling")) board.cooling = {j["cooling"].value("ambient", 25.0), j["cooling"].value("air_speed", 0.0)};
        for (const json& entry : j.value("offers", json::array())) {
            Offer offer;
            offer.mpn = entry.value("mpn", "");
            offer.supplier = entry.value("supplier", "");
            offer.sku = entry.value("sku", "");
            offer.currency = entry.value("currency", "EUR");
            offer.url = entry.value("url", "");
            offer.fetched = entry.value("fetched", "");
            offer.stock = entry.value("stock", -1);
            offer.minimum = std::max(1, entry.value("minimum", 1));
            offer.multiple = std::max(1, entry.value("multiple", 1));
            for (const json& price : entry.value("breaks", json::array())) {
                if (price.is_array() && price.size() == 2) offer.breaks.push_back({price[0].get<int>(), price[1].get<double>()});
            }
            if (!offer.mpn.empty() || !offer.sku.empty()) board.offers.push_back(offer);
        }
        if (j.contains("jobs")) board.jobs = jobsFrom(j["jobs"]);
        for (const json& entry : j.value("variants", json::array())) {
            Board::Variant variant;
            variant.name = entry.value("name", "");
            // The lists are kept while they are gone through: a range over a temporary would be gone at once.
            const json left = entry.value("not_placed", json::array()), values = entry.value("values", json::object());
            for (const json& reference : left) variant.notPlaced.insert(reference.get<std::string>());
            for (const auto& [reference, value] : values.items()) variant.values[reference] = value.get<std::string>();
            if (entry.contains("fields")) variant.fields = entry["fields"].get<std::map<std::string, std::map<std::string, std::string>>>();
            if (!variant.name.empty() && board.findVariant(variant.name) < 0) board.variants.push_back(variant);
        }
        for (const json& corners : j.value("cutouts", json::array())) {
            std::vector<Point> cutout;
            for (const json& p : corners) cutout.push_back(toPoint(p));
            if (cutout.size() >= 3) board.cutouts.push_back(cutout);
        }
        for (const json& entry : j.value("rule_areas", json::array())) {
            RuleArea area;
            area.name = entry.value("name", "");
            const std::string layer = entry.value("layer", "all");
            if (layer != "all") {
                for (int i = 0; i < board.copperLayers; ++i) {
                    if (board.layerName(i) == layer) area.layer = i;
                }
            }
            area.clearance = entry.value("clearance", Coord{0});
            area.minTrackWidth = entry.value("min_track_width", Coord{0});
            area.trackWidth = entry.value("track_width", json(0)).is_number_integer() ? std::max<Coord>(0, entry.value("track_width", Coord{0})) : 0;
            const Coord diameter = entry.value("via_diameter", json(0)).is_number_integer() ? entry.value("via_diameter", Coord{0}) : 0;
            const Coord drill = entry.value("via_drill", json(0)).is_number_integer() ? entry.value("via_drill", Coord{0}) : 0;
            if (drill > 0 && diameter > drill) area.viaDiameter = diameter, area.viaDrill = drill;
            for (const json& p : entry.value("outline", json::array())) area.outline.push_back(toPoint(p));
            area.group = entry.value("group", json(0)).is_number_integer() ? entry.value("group", 0) : 0;
            if (area.outline.size() >= 3) board.ruleAreas.push_back(area);
        }
        for (const json& k : j.value("keepouts", json::array())) {
            Keepout keepout;
            const std::string layer = k.value("layer", std::string("all"));
            keepout.layer = layer == "all" ? -1 : board.findLayer(layer);
            if (layer != "all" && keepout.layer < 0) {
                throw std::runtime_error("Unknown layer: " + layer);
            }
            for (const json& p : k.value("outline", json::array())) keepout.outline.push_back(toPoint(p));
            keepout.copper = k.value("copper", true);
            keepout.parts = k.value("parts", false);
            keepout.tracks = k.value("tracks", true);
            keepout.vias = k.value("vias", true);
            keepout.group = k.value("group", json(0)).is_number_integer() ? k.value("group", 0) : 0;
            board.keepouts.push_back(keepout);
        }
        if (j.contains("schematic")) {
            board.schematic = schematicFrom(j["schematic"]);
        }
        for (const json& part : j.value("mechanical", json::array())) board.parts.push_back(partFrom(part));
        for (const json& d : j.value("dimensions", json::array())) {
            Dimension dimension;
            dimension.name = d.value("name", "");
            const std::string axis = d.value("axis", "x");
            dimension.axis = axis.empty() ? 'x' : axis[0];
            dimension.from = anchorFrom(d.at("from"));
            dimension.to = anchorFrom(d.at("to"));
            if (d.contains("held") && d["held"].is_number()) dimension.held = true, dimension.value = d["held"].get<double>();
            board.dimensions.push_back(dimension);
        }
        checkBoard(board);
        fillZones(board);
        return board;
    } catch (const json::exception& error) {
        throw std::runtime_error(std::string("The board file is damaged: ") + error.what());
    }
}

std::string writeLibrary(const std::vector<Footprint>& footprints, const std::vector<SymbolDef>& symbols, bool withModels) {
    // One footprint or symbol per line: compact, and a change to one part is
    // one changed line for version control.
    std::string text = "{\n \"format\": \"ctrlboard-library\",\n \"version\": " + std::to_string(kFormatVersion) +
                       ",\n \"units\": \"nm\",\n \"footprints\": [";
    ModelTable table;
    for (std::size_t i = 0; i < footprints.size(); ++i) {
        text += (i ? ",\n  " : "\n  ") + footprintJson(footprints[i], nullptr, withModels ? &table : nullptr).dump();
    }
    text += footprints.empty() ? "],\n \"symbols\": [" : "\n ],\n \"symbols\": [";
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        text += (i ? ",\n  " : "\n  ") + symbolDefJson(symbols[i]).dump();
    }
    text += symbols.empty() ? "]" : "\n ]";
    if (!table.models.empty()) {
        text += ",\n \"models\": {";
        bool first = true;
        for (const auto& [name, mesh] : table.models) {
            text += (first ? "\n  " : ",\n  ") + ModelTable::line(name, *mesh);
            first = false;
        }
        text += "\n }";
    }
    text += "\n}\n";
    return text;
}

std::vector<Footprint> readLibrary(const std::string& text) {
    try {
        const json j = parsed(text);
        if (j.value("format", "") != "ctrlboard-library") {
            throw std::runtime_error("This is not a ctrlEDA library file");
        }
        std::vector<Footprint> footprints;
        ModelTable table;
        table.read(j);
        for (const json& footprint : j.value("footprints", json::array())) footprints.push_back(footprintFrom(footprint, nullptr, &table));
        return footprints;
    } catch (const json::exception& error) {
        throw std::runtime_error(std::string("The library file is damaged: ") + error.what());
    }
}

void readLibraryParts(const std::string& text, std::vector<Footprint>& footprints, std::vector<SymbolDef>& symbols) {
    try {
        const json j = parsed(text);
        if (j.value("format", "") != "ctrlboard-library") {
            throw std::runtime_error("This is not a ctrlEDA library file");
        }
        ModelTable table;
        table.read(j);
        if (const auto found = j.find("footprints"); found != j.end() && found->is_array()) {
            footprints.reserve(found->size());
            for (const json& footprint : *found) footprints.push_back(footprintFrom(footprint, nullptr, &table));
        }
        if (const auto found = j.find("symbols"); found != j.end() && found->is_array()) {
            symbols.reserve(found->size());
            for (const json& symbol : *found) symbols.push_back(symbolDefFrom(symbol));
        }
    } catch (const json::exception& error) {
        throw std::runtime_error(std::string("The library file is damaged: ") + error.what());
    }
}

namespace {

// A part on a line of a library file without its pads, pins and drawings, and how many pads or pins it has. nullopt when
// the line is not one object from its first letter to its last.
struct PartHead {
    std::string text;
    std::size_t pieces = 0;
};
std::optional<PartHead> headOf(std::string_view line) {
    PartHead head;
    head.text = "{";
    std::size_t at = 0;
    const auto string = [&]() -> bool {   // from a quote to behind the quote that ends it
        if (at >= line.size() || line[at] != '"') return false;
        for (++at; at < line.size(); ++at) {
            if (line[at] == '\\') ++at;
            else if (line[at] == '"') return ++at, true;
        }
        return false;
    };
    // Over one value; how many values lie in it when it is a list.
    const auto value = [&](std::size_t& inside) -> bool {
        inside = 0;
        if (at < line.size() && line[at] == '"') return string();
        std::string open;
        bool some = false;
        for (; at < line.size(); ++at) {
            const char c = line[at];
            if (c == '"') {
                some = true;
                if (!string()) return false;
                --at;
            } else if (c == '[' || c == '{') {
                if (open.size() == 1) some = true;
                open += c;
                if (open.size() > 1000) return false;
            } else if (c == ']' || c == '}') {
                if (open.empty()) return true;   // of what the value is in
                if (open.back() != (c == ']' ? '[' : '{')) return false;
                open.pop_back();
                if (open.empty()) return inside += some, ++at, true;
            } else if (c == ',') {
                if (open.empty()) return true;
                if (open.size() == 1) ++inside;
            } else if (c != ' ' && open.size() == 1) {
                some = true;
            }
        }
        return open.empty();
    };
    if (line.empty() || line[0] != '{') return std::nullopt;
    ++at;
    if (at < line.size() && line[at] == '}') return at + 1 == line.size() ? std::optional(PartHead{"{}", 0}) : std::nullopt;
    for (;;) {
        const std::size_t from = at;
        if (!string()) return std::nullopt;
        const std::string_view key = line.substr(from + 1, at - from - 2);
        if (at >= line.size() || line[at] != ':') return std::nullopt;
        ++at;
        std::size_t inside = 0;
        const std::size_t start = at;
        if (!value(inside) || at == start || at >= line.size()) return std::nullopt;
        if (key == "pads" || key == "pins") head.pieces = inside;
        if (key == "pads") {
            head.text += (head.text.size() > 1 ? ",\"pads\":[]" : "\"pads\":[]");
        } else if (key != "pins" && key != "graphics") {
            if (head.text.size() > 1) head.text += ',';
            head.text += line.substr(from, at - from);
        }
        if (line[at] == '}') break;
        if (line[at] != ',') return std::nullopt;
        ++at;
    }
    if (at + 1 != line.size()) return std::nullopt;
    head.text += '}';
    return head;
}

// A part whose line turns out damaged when it is wanted: its name and a word of what happened, nothing to place.
template <typename T, typename Read>
T readWhole(const std::string& line, const std::string& name, Read read) {
    try {
        return read(parsed(line));
    } catch (const std::exception& error) {
        T part;
        part.name = name;
        part.fields["damaged"] = error.what();
        return part;
    }
}

// The index of a file written as writeLibrary() writes it, a part to a line; nullopt for any other.
std::optional<LibraryIndex> indexLines(const std::shared_ptr<const std::string>& text) {
    LibraryIndex index;
    const std::string_view all = *text;
    std::size_t at = 0;
    const auto line = [&] {
        const std::size_t end = std::min(all.find('\n', at), all.size());
        std::string_view one = all.substr(at, end - at);
        at = std::min(end + 1, all.size());
        while (!one.empty() && (one.back() == '\r' || one.back() == ' ')) one.remove_suffix(1);
        while (!one.empty() && one.front() == ' ') one.remove_prefix(1);
        return one;
    };
    if (line() != "{" || line() != "\"format\": \"ctrlboard-library\",") return std::nullopt;
    int lists = 0;
    for (;;) {
        const std::string_view head = line();
        if (head.rfind("\"version\": ", 0) == 0 || head.rfind("\"units\": \"nm\"", 0) == 0) continue;
        const bool footprints = head.rfind("\"footprints\": [", 0) == 0;
        if (!footprints && head.rfind("\"symbols\": [", 0) != 0) return std::nullopt;
        ++lists;
        std::string_view end = head.substr(head.find('[') + 1);
        while (end.empty()) {
            if (at >= all.size()) return std::nullopt;
            std::string_view one = line();
            if (one == "]" || one == "],") {
                end = one;
                break;
            }
            if (one.empty()) continue;   // between the brackets of a list without parts
            if (one.back() == ',') one.remove_suffix(1);
            const std::optional<PartHead> found = headOf(one);
            if (!found) return std::nullopt;
            const std::size_t from = static_cast<std::size_t>(one.data() - all.data()), length = one.size();
            if (footprints) {
                Footprint part = footprintFrom(parsed(found->text), nullptr);
                const std::string name = part.name;
                index.footprints.push_back(std::make_shared<core::ShelfPart<Footprint>>(name, std::move(part), found->pieces, [text, from, length, name] {
                    return readWhole<Footprint>(text->substr(from, length), name, [](const json& j) { return footprintFrom(j, nullptr); });
                }));
            } else {
                SymbolDef part = symbolDefFrom(parsed(found->text));
                const std::string name = part.name;
                index.symbols.push_back(std::make_shared<core::ShelfPart<SymbolDef>>(name, std::move(part), found->pieces, [text, from, length, name] {
                    return readWhole<SymbolDef>(text->substr(from, length), name, symbolDefFrom);
                }));
            }
        }
        if (end == "],") continue;
        if (end != "]" || line() != "}" || lists > 2) return std::nullopt;
        while (at < all.size()) if (!line().empty()) return std::nullopt;
        return index;
    }
}

}  // namespace

LibraryIndex indexLibrary(std::string text) {
    const auto kept = std::make_shared<const std::string>(std::move(text));
    try {
        if (std::optional<LibraryIndex> index = indexLines(kept)) return std::move(*index);
    } catch (const std::exception&) {
        // Read as any other file: that says what is wrong with it.
    }
    std::vector<Footprint> footprints;
    std::vector<SymbolDef> symbols;
    readLibraryParts(*kept, footprints, symbols);
    LibraryIndex index;
    for (Footprint& part : footprints) {
        const std::string name = part.name;
        index.footprints.push_back(std::make_shared<core::ShelfPart<Footprint>>(name, std::move(part)));
    }
    for (SymbolDef& part : symbols) {
        const std::string name = part.name;
        index.symbols.push_back(std::make_shared<core::ShelfPart<SymbolDef>>(name, std::move(part)));
    }
    return index;
}

std::vector<SymbolDef> readLibrarySymbols(const std::string& text) {
    try {
        const json j = parsed(text);
        if (j.value("format", "") != "ctrlboard-library") {
            throw std::runtime_error("This is not a ctrlEDA library file");
        }
        std::vector<SymbolDef> symbols;
        for (const json& symbol : j.value("symbols", json::array())) symbols.push_back(symbolDefFrom(symbol));
        return symbols;
    } catch (const json::exception& error) {
        throw std::runtime_error(std::string("The library file is damaged: ") + error.what());
    }
}

std::string readTextFile(const std::string& path) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open " + path);
    }
    std::error_code unknown;
    const std::uintmax_t size = std::filesystem::file_size(std::filesystem::path(path), unknown);
    if (!unknown) checkFileSize(static_cast<std::size_t>(std::min<std::uintmax_t>(size, SIZE_MAX)), ImportLimits::fileBytes, path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

namespace {

// The text in the file, written straight over what it held.
void writeInPlace(const std::filesystem::path& path, const std::string& text, const std::string& name) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
    file.close();
    if (!file) {
        throw std::runtime_error("Cannot write " + name);
    }
}

}  // namespace

// The text goes to a file beside the one named, and only when all of it is there does that file take the
// name: a crash, a full disk or a lost network drive in the middle of saving leaves the file as it was.
void writeTextFile(const std::string& name, const std::string& text) {
    namespace fs = std::filesystem;
    fs::path path(name);
    std::error_code error;
    // A link stays a link: the file it points to gets the text.
    if (fs::is_symlink(path, error)) {
        const fs::path target = fs::read_symlink(path, error);
        if (!error) path = target.is_absolute() ? target : path.parent_path() / target;
    }
    const fs::file_status status = fs::status(path, error);
    const bool existed = !error && fs::exists(status);
    if (existed && (status.permissions() & fs::perms::owner_write) == fs::perms::none) {
        throw std::runtime_error("Cannot write " + name + ": the file is read-only");
    }
    fs::path part = path;
    part += ".saving";
    {
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        if (!file) {
            // A folder where no new file may be made, though the file itself may be written.
            writeInPlace(path, text, name);
            return;
        }
        file << text;
        file.close();
        if (!file) {
            fs::remove(part, error);
            throw std::runtime_error("Cannot write " + name);
        }
    }
    if (existed) fs::permissions(part, status.permissions(), error);
    std::error_code renamed;
    fs::rename(part, path, renamed);
    if (renamed) {
        // Windows refuses to replace a file another program holds open (a virus scanner, a backup):
        // the text is copied over it instead.
        std::error_code copied;
        fs::copy_file(part, path, fs::copy_options::overwrite_existing, copied);
        fs::remove(part, error);
        if (copied) throw std::runtime_error("Cannot write " + name + ": " + copied.message());
    }
}

void saveBoard(const Board& board, const std::string& path) { writeTextFile(path, writeBoard(board)); }
Board loadBoard(const std::string& path) { return readBoard(readTextFile(path)); }

}  // namespace ctrleda::io
