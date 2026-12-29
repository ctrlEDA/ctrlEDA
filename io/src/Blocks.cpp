#include "ctrleda/io/Blocks.h"

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/SheetLayout.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <filesystem>
#include <functional>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ctrleda::io {

using namespace core;
using nlohmann::json;

namespace {

struct Box {
    Coord minX = 0, minY = 0, maxX = 0, maxY = 0;
    bool any = false;
    void add(Point p) {
        minX = any ? std::min(minX, p.x) : p.x, maxX = any ? std::max(maxX, p.x) : p.x;
        minY = any ? std::min(minY, p.y) : p.y, maxY = any ? std::max(maxY, p.y) : p.y;
        any = true;
    }
    bool holds(Point p) const { return any && p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY; }
};

void shiftSheet(Schematic& sheet, Point by) {
    const auto to = [&](Point& p) { p = {p.x + by.x, p.y + by.y}; };
    for (SchSymbol& symbol : sheet.symbols) to(symbol.position);
    for (SchWire& wire : sheet.wires) to(wire.a), to(wire.b);
    for (SchLabel& label : sheet.labels) to(label.at);
    for (SchText& text : sheet.texts) to(text.at);
    for (SchImage& image : sheet.images) to(image.at);
    for (SchTable& table : sheet.tables) to(table.at);
    for (Point& point : sheet.noConnects) to(point);
    for (SymbolGraphic& drawing : sheet.drawings) moveGraphic(drawing, by);
    for (SchSheetBox& box : sheet.boxes) {
        to(box.position);
        for (SheetPin& pin : box.pins) to(pin.at);
    }
}

std::set<std::string> partsOf(const Schematic& schematic) {
    std::set<std::string> parts;
    for (const SchSymbol& symbol : flattenSchematic(schematic).symbols) {
        if (!symbol.symbol.power && !symbol.reference.empty() && symbol.reference.front() != '#') parts.insert(symbol.reference);
    }
    return parts;
}

}  // namespace

Schematic cutPiece(const Schematic& sheet, Point low, Point high) {
    Box box;
    box.add(low), box.add(high);
    Schematic piece;
    piece.sheet = sheet.sheet;
    for (const SchSymbol& symbol : sheet.symbols) {
        bool in = box.holds(symbol.position);
        for (const SymbolPin& pin : symbol.symbol.pins) in = in && box.holds(pinPosition(symbol, pin));
        if (in) piece.symbols.push_back(symbol);
    }
    for (const SchWire& wire : sheet.wires) if (box.holds(wire.a) && box.holds(wire.b)) piece.wires.push_back(wire);
    for (const SchLabel& label : sheet.labels) if (box.holds(label.at)) piece.labels.push_back(label);
    for (const SchText& text : sheet.texts) if (box.holds(text.at)) piece.texts.push_back(text);
    for (const SchImage& image : sheet.images) if (box.holds(image.at)) piece.images.push_back(image);
    for (const SchTable& table : sheet.tables) if (box.holds(table.at)) piece.tables.push_back(table);
    for (Point point : sheet.noConnects) if (box.holds(point)) piece.noConnects.push_back(point);
    for (const SymbolGraphic& drawing : sheet.drawings) {
        const std::vector<Point> corners = graphicCorners(drawing);
        if (!corners.empty() && std::all_of(corners.begin(), corners.end(), [&](Point p) { return box.holds(p); })) piece.drawings.push_back(drawing);
    }
    for (std::size_t i = 0; i < std::min(sheet.boxes.size(), sheet.children.size()); ++i) {
        const SchSheetBox& one = sheet.boxes[i];
        if (!box.holds(one.position) || !box.holds({one.position.x + one.width, one.position.y + one.height})) continue;
        piece.boxes.push_back(one);
        piece.children.push_back(sheet.children[i]);
    }
    // A box that repeats one left behind is a sheet of its own here.
    for (SchSheetBox& one : piece.boxes) {
        if (!one.copyOf.empty() && std::none_of(piece.boxes.begin(), piece.boxes.end(), [&](const SchSheetBox& other) { return other.name == one.copyOf; })) one.copyOf.clear();
    }
    return piece;
}

DesignBlock makeBlock(const Board& board, const Schematic& piece, const std::string& name, bool layout) {
    DesignBlock block;
    block.name = name;
    block.board.name = name;
    block.board.copperLayers = board.copperLayers;
    block.board.schematic = piece;
    const std::map<std::string, std::string> aliases = busAliases(board.schematic);
    for (const auto& [alias, members] : aliases) block.board.schematic.busAliases.emplace(alias, members);
    if (!layout) return block;
    const std::set<std::string> parts = partsOf(piece);
    Box room;
    std::set<int> nets;
    std::map<int, int> index{{0, 0}};
    const auto netOf = [&](int net) {
        const auto known = index.find(net);
        if (known != index.end()) return known->second;
        return index[net] = block.board.addNet(board.nets[static_cast<std::size_t>(net)].name);
    };
    for (const Footprint& footprint : board.footprints) {
        if (!parts.count(footprint.reference)) continue;
        Footprint copy = footprint;
        copy.group = 0;
        copy.locked = false;
        room.add(footprint.position);
        for (Pad& pad : copy.pads) {
            const Shape shape = padShape(footprint, pad);
            room.add({toCoord(shape.min().x), toCoord(shape.min().y)}), room.add({toCoord(shape.max().x), toCoord(shape.max().y)});
            if (pad.net > 0) nets.insert(pad.net);
            pad.net = netOf(pad.net);
        }
        for (const FootprintGraphic& graphic : footprint.graphics) {
            if (graphic.layer != DrawLayer::Courtyard) continue;
            for (Point p : {graphic.a, graphic.b}) room.add(footprintPoint(footprint, p));
            for (Point p : graphic.points) room.add(footprintPoint(footprint, p));
        }
        block.board.footprints.push_back(std::move(copy));
    }
    if (block.board.footprints.empty()) return block;
    const Coord margin = fromMm(1);
    room.minX -= margin, room.minY -= margin, room.maxX += margin, room.maxY += margin;
    for (const Track& track : board.tracks) {
        if (!nets.count(track.net) || !room.holds(track.a) || !room.holds(track.b)) continue;
        Track copy = track;
        copy.net = netOf(track.net), copy.group = 0, copy.locked = false, copy.id = 0;
        block.board.tracks.push_back(copy);
    }
    for (const Via& via : board.vias) {
        if (!nets.count(via.net) || !room.holds(via.position)) continue;
        Via copy = via;
        copy.net = netOf(via.net), copy.group = 0, copy.locked = false, copy.id = 0, copy.stitching.clear();
        block.board.vias.push_back(copy);
    }
    const auto within = [&](const std::vector<Point>& outline) {
        return outline.size() >= 3 && std::all_of(outline.begin(), outline.end(), [&](Point p) { return room.holds(p); });
    };
    for (const Zone& zone : board.zones) {
        if (!within(zone.outline)) continue;
        Zone copy = zone;
        copy.net = netOf(zone.net);
        copy.fill.clear(), copy.filled.clear();
        block.board.zones.push_back(copy);
    }
    for (const Keepout& keepout : board.keepouts) if (within(keepout.outline)) block.board.keepouts.push_back(keepout);
    for (const FootprintGraphic& drawing : board.drawings) {
        bool in = room.holds(drawing.a) && (drawing.kind == FootprintGraphic::Kind::Circle || drawing.kind == FootprintGraphic::Kind::Text || room.holds(drawing.b));
        if (drawing.kind == FootprintGraphic::Kind::Polygon) in = within(drawing.points);
        if (!in || drawing.layer == DrawLayer::Edge) continue;
        block.board.drawings.push_back(drawing);
        block.board.drawings.back().group = 0;
        block.board.drawings.back().id = 0;
    }
    return block;
}

std::string writeBlock(const DesignBlock& block) {
    json j;
    j["format"] = "ctrlblock";
    j["version"] = 1;
    j["name"] = block.name;
    if (!block.description.empty()) j["description"] = block.description;
    if (!block.keywords.empty()) j["keywords"] = block.keywords;
    j["design"] = json::parse(writeBoard(block.board));
    return j.dump(1) + "\n";
}

DesignBlock readBlock(const std::string& text) {
    try {
        const json j = json::parse(text);
        if (!j.is_object() || j.value("format", "") != "ctrlblock" || !j.contains("design")) throw std::runtime_error("this is not a block of ctrlEDA");
        if (j.value("version", 0) > 1) throw std::runtime_error("the block was made by a newer ctrlEDA");
        DesignBlock block;
        block.name = j.value("name", "");
        block.description = j.value("description", "");
        block.keywords = j.value("keywords", "");
        block.board = readBoard(j["design"].dump());
        return block;
    } catch (const json::exception&) {
        throw std::runtime_error("the block cannot be read");
    }
}

void saveBlock(const DesignBlock& block, const std::string& path) {
    std::ofstream file(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    file << writeBlock(block);
    file.close();
    if (!file) throw std::runtime_error("cannot write " + path);
}

DesignBlock loadBlock(const std::string& path) {
    std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path);
    std::ostringstream text;
    text << file.rdbuf();
    return readBlock(text.str());
}

BlockReport insertBlock(Board& target, const DesignBlock& block, const BlockPlace& place, const std::map<std::string, Footprint>& library) {
    Board board = target;   // worked on aside: when something is wrong the board is as it was
    BlockReport report;
    Schematic piece = block.board.schematic;
    // Free references, the units of one part keeping one.
    Schematic counted = flattenSchematic(board.schematic);
    for (const Footprint& footprint : board.footprints) {
        if (counted.findSymbol(footprint.reference) >= 0) continue;
        SchSymbol taken;
        taken.reference = footprint.reference;
        counted.symbols.push_back(taken);
    }
    const std::function<void(Schematic&)> number = [&](Schematic& sheet) {
        for (SchSymbol& symbol : sheet.symbols) {
            auto known = report.references.find(symbol.reference);
            if (known == report.references.end()) {
                std::string prefix = symbol.reference;
                while (!prefix.empty() && (std::isdigit(static_cast<unsigned char>(prefix.back())) || prefix.back() == '?')) prefix.pop_back();
                if (prefix.empty()) prefix = symbol.symbol.prefix.empty() ? "U" : symbol.symbol.prefix;
                SchSymbol taken;
                taken.reference = counted.nextReference(prefix);
                counted.symbols.push_back(taken);
                known = report.references.emplace(symbol.reference, taken.reference).first;
            }
            symbol.reference = known->second;
            symbol.id = 0;
        }
        for (Schematic& child : sheet.children) number(child);
    };
    number(piece);
    ownDrawings(board.schematic, piece);
    Schematic* sheet = board.schematic.sheetAt(place.sheet);
    if (!sheet) throw std::runtime_error("there is no such sheet");
    const auto freeName = [](const Schematic& where, const std::string& wanted) {
        std::string name = wanted;
        for (int n = 2; std::any_of(where.boxes.begin(), where.boxes.end(), [&](const SchSheetBox& box) { return box.name == name; }); ++n) name = wanted + " " + std::to_string(n);
        return name;
    };
    const auto snap = [](Coord value) { return static_cast<Coord>(std::llround(static_cast<double>(value) / static_cast<double>(kSchematicGrid))) * kSchematicGrid; };
    if (place.asSheet) {
        SchSheetBox box;
        box.name = freeName(*sheet, !place.sheetName.empty() ? place.sheetName : block.name.empty() ? "Block" : block.name);
        box.position = {snap(place.at.x), snap(place.at.y) - box.height};
        const int index = sheet->addSheet(box);
        const SheetInfo frame = sheet->children[static_cast<std::size_t>(index)].sheet;
        sheet->children[static_cast<std::size_t>(index)] = piece;
        Schematic& made = sheet->children[static_cast<std::size_t>(index)];
        made.frame = sheet->frame;
        if (made.sheet.paper.empty()) made.sheet = frame;
        made.sheet.title = sheet->boxes[static_cast<std::size_t>(index)].name;
        syncSheetPins(*sheet, index);
    } else {
        Box room;
        for (const SchSymbol& symbol : piece.symbols) {
            room.add(symbol.position);
            for (const SymbolPin& pin : symbol.symbol.pins) room.add(pinPosition(symbol, pin));
        }
        for (const SchWire& wire : piece.wires) room.add(wire.a), room.add(wire.b);
        for (const SchLabel& label : piece.labels) room.add(label.at);
        for (const SchSheetBox& box : piece.boxes) room.add(box.position), room.add({box.position.x + box.width, box.position.y + box.height});
        for (const SymbolGraphic& drawing : piece.drawings) for (Point p : graphicCorners(drawing)) room.add(p);
        // Moved by whole steps of the grid, so that every pin stays where a wire can reach it.
        shiftSheet(piece, {snap(place.at.x - room.minX), snap(place.at.y - room.maxY)});
        const auto append = [](auto& to, const auto& from) { to.insert(to.end(), from.begin(), from.end()); };
        std::map<std::string, std::string> renamed;
        for (std::size_t i = 0; i < piece.boxes.size(); ++i) {
            const std::string was = piece.boxes[i].name;
            piece.boxes[i].name = freeName(*sheet, was);
            renamed[was] = piece.boxes[i].name;
            if (!piece.boxes[i].copyOf.empty() && renamed.count(piece.boxes[i].copyOf)) piece.boxes[i].copyOf = renamed[piece.boxes[i].copyOf];
            sheet->boxes.push_back(piece.boxes[i]);
            sheet->children.push_back(piece.children[i]);
        }
        append(sheet->symbols, piece.symbols), append(sheet->wires, piece.wires), append(sheet->labels, piece.labels), append(sheet->texts, piece.texts);
        append(sheet->images, piece.images), append(sheet->tables, piece.tables), append(sheet->noConnects, piece.noConnects), append(sheet->drawings, piece.drawings);
    }
    for (const auto& [name, members] : block.board.schematic.busAliases) board.schematic.busAliases.emplace(name, members);
    if (!place.sheet.empty()) repeatSheets(board.schematic, place.sheet);

    // The parts of the block on the board, and only those.
    std::set<std::string> made;
    for (const auto& [was, now] : report.references) made.insert(now);
    Netlist netlist = schematicNetlist(board.schematic);
    std::erase_if(netlist.components, [&](const NetlistComponent& component) { return !made.count(component.reference); });
    for (NetlistNet& net : netlist.nets) std::erase_if(net.pins, [&](const auto& pin) { return !made.count(pin.first); });
    std::erase_if(netlist.nets, [](const NetlistNet& net) { return net.pins.empty(); });
    std::map<std::string, Footprint> known = library;
    for (const Footprint& footprint : block.board.footprints) {
        if (known.count(footprint.name)) continue;
        Footprint bare = footprint;
        bare.reference.clear(), bare.position = {}, bare.rotation = 0, bare.side = Side::Front, bare.group = 0;
        for (Pad& pad : bare.pads) pad.net = 0;
        known.emplace(footprint.name, bare);
    }
    report.netlist = applyNetlist(board, netlist, known);

    if (place.layout && block.hasLayout()) {
        Box room;
        for (const Footprint& footprint : block.board.footprints) {
            room.add(footprint.position);
            for (const Pad& pad : footprint.pads) {
                const Shape shape = padShape(footprint, pad);
                room.add({toCoord(shape.min().x), toCoord(shape.min().y)}), room.add({toCoord(shape.max().x), toCoord(shape.max().y)});
            }
        }
        const Point by{place.boardAt.x - room.minX, place.boardAt.y - room.minY};
        const auto moved = [&](Point p) { return Point{p.x + by.x, p.y + by.y}; };
        report.group = board.freeGroup();
        std::map<int, int> nets{{0, 0}};
        for (const Footprint& footprint : block.board.footprints) {
            const auto now = report.references.find(footprint.reference);
            const int index = now == report.references.end() ? -1 : board.findFootprint(now->second);
            if (index < 0) continue;
            Footprint& there = board.footprints[static_cast<std::size_t>(index)];
            Footprint laid = footprint;
            laid.reference = there.reference, laid.value = there.value, laid.fields = there.fields, laid.schematicFields = there.schematicFields, laid.doNotPlace = there.doNotPlace;
            if (!laid.model && there.name == laid.name) laid.model = there.model;
            laid.position = moved(footprint.position);
            laid.group = report.group;
            std::map<std::string, int> pads;
            for (const Pad& pad : there.pads) pads.emplace(pad.name, pad.net);
            for (Pad& pad : laid.pads) {
                const int was = pad.net;
                pad.net = pads.count(pad.name) ? pads[pad.name] : 0;
                if (was > 0 && pad.net > 0) nets.emplace(was, pad.net);
            }
            there = laid;
        }
        const auto netOf = [&](int net) {
            if (const auto found = nets.find(net); found != nets.end()) return found->second;
            return nets[net] = board.addNet(block.board.nets[static_cast<std::size_t>(net)].name);
        };
        const int last = board.copperLayers - 1, lastThere = block.board.copperLayers - 1;
        const auto layerOf = [&](int layer) { return layer == lastThere ? last : layer < last ? layer : -1; };
        for (const Track& track : block.board.tracks) {
            const int layer = layerOf(track.layer);
            if (layer < 0) { ++report.left; continue; }
            Track copy = track;
            copy.net = netOf(track.net), copy.layer = layer, copy.a = moved(track.a), copy.b = moved(track.b), copy.group = report.group;
            board.tracks.push_back(copy);
            ++report.tracks;
        }
        for (const Via& via : block.board.vias) {
            Via copy = via;
            copy.net = netOf(via.net), copy.position = moved(via.position), copy.group = report.group;
            if (!viaIsThrough(block.board, via)) {
                const int from = layerOf(viaFirstLayer(block.board, via)), to = layerOf(viaLastLayer(block.board, via));
                if (from < 0 || to < 0 || from == to) { ++report.left; continue; }
                setViaLayers(board, copy, from, to);
            } else copy.from = 0, copy.to = -1;
            if (copy.backDrill > 0 && last != lastThere) copy.backDrill = 0;
            board.vias.push_back(copy);
            ++report.vias;
        }
        for (const Zone& zone : block.board.zones) {
            const int layer = layerOf(zone.layer);
            if (layer < 0) { ++report.left; continue; }
            Zone copy = zone;
            copy.net = netOf(zone.net), copy.layer = layer;
            for (Point& p : copy.outline) p = moved(p);
            board.zones.push_back(copy);
        }
        for (Keepout keepout : block.board.keepouts) {
            if (keepout.layer >= 0 && (keepout.layer = layerOf(keepout.layer)) < 0) continue;
            for (Point& p : keepout.outline) p = moved(p);
            board.keepouts.push_back(keepout);
        }
        for (FootprintGraphic drawing : block.board.drawings) {
            drawing.a = moved(drawing.a);
            if (drawing.kind != FootprintGraphic::Kind::Circle && drawing.kind != FootprintGraphic::Kind::Text) drawing.b = moved(drawing.b);
            for (Point& p : drawing.points) p = moved(p);
            drawing.group = report.group;
            board.drawings.push_back(drawing);
        }
        if (!board.zones.empty()) fillZones(board);
    }
    target = std::move(board);
    return report;
}

}  // namespace ctrleda::io
