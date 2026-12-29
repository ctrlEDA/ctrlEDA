#include "ctrleda/io/SheetLayout.h"

#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/Outputs.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <numeric>
#include <set>

namespace ctrleda::io {

using namespace core;

namespace {

constexpr Coord kGrid = kSchematicGrid;

Coord snapped(double value) { return static_cast<Coord>(std::llround(value / static_cast<double>(kGrid))) * kGrid; }

struct Room {
    double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
    bool empty() const { return minX > maxX; }
    double width() const { return maxX - minX; }
    double height() const { return maxY - minY; }
    void add(const Room& other) {
        minX = std::min(minX, other.minX), minY = std::min(minY, other.minY);
        maxX = std::max(maxX, other.maxX), maxY = std::max(maxY, other.maxY);
    }
    Room grown(double by) const { return {minX - by, minY - by, maxX + by, maxY + by}; }
    Room moved(double x, double y) const { return {minX + x, minY + y, maxX + x, maxY + y}; }
    bool holds(const Room& other) const { return other.minX >= minX && other.minY >= minY && other.maxX <= maxX && other.maxY <= maxY; }
    bool meets(const Room& other) const { return other.minX < maxX && other.maxX > minX && other.minY < maxY && other.maxY > minY; }
};

Room roomOf(const SchematicFrame& frame) { return {frame.minX, frame.minY, frame.maxX, frame.maxY}; }

// Everything a sheet has, one after another: the kind and its index there.
enum class Kind { Symbol, Wire, Label, Text, Drawing, Image, Table, NoConnect, Box };
struct Item {
    Kind kind;
    std::size_t index;
};

std::vector<Item> itemsOf(const Schematic& sheet) {
    std::vector<Item> items;
    const auto add = [&](Kind kind, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) items.push_back({kind, i});
    };
    add(Kind::Symbol, sheet.symbols.size());
    add(Kind::Wire, sheet.wires.size());
    add(Kind::Label, sheet.labels.size());
    add(Kind::Text, sheet.texts.size());
    add(Kind::Drawing, sheet.drawings.size());
    add(Kind::Image, sheet.images.size());
    add(Kind::Table, sheet.tables.size());
    add(Kind::NoConnect, sheet.noConnects.size());
    add(Kind::Box, sheet.boxes.size());
    return items;
}

// The room one thing takes. A name is measured on its own sheet: the way its flag points comes from what it sits on.
Room roomOf(const Schematic& sheet, const Item& item) {
    if (item.kind == Kind::Label) {
        const LabelLayout layout = labelLayout(sheet, sheet.labels[item.index], 1'500'000);
        return {static_cast<double>(std::min(layout.low.x, layout.high.x)), static_cast<double>(std::min(layout.low.y, layout.high.y)),
                static_cast<double>(std::max(layout.low.x, layout.high.x)), static_cast<double>(std::max(layout.low.y, layout.high.y))};
    }
    Schematic alone;
    switch (item.kind) {
        case Kind::Symbol: alone.symbols.push_back(sheet.symbols[item.index]); break;
        case Kind::Wire: alone.wires.push_back(sheet.wires[item.index]); break;
        case Kind::Text: alone.texts.push_back(sheet.texts[item.index]); break;
        case Kind::Drawing: alone.drawings.push_back(sheet.drawings[item.index]); break;
        case Kind::Image: alone.images.push_back(sheet.images[item.index]); break;
        case Kind::Table: alone.tables.push_back(sheet.tables[item.index]); break;
        case Kind::NoConnect: alone.noConnects.push_back(sheet.noConnects[item.index]); break;
        case Kind::Box: alone.boxes.push_back(sheet.boxes[item.index]); break;
        case Kind::Label: break;
    }
    return roomOf(drawingBounds(alone));
}

// The room inside the inner border of a sheet, and its title block.
Room insideOf(const Schematic& sheet) { return roomOf(schematicFrame(sheet)).grown(-(sheet.frame.margin + sheet.frame.gap) * 1e6); }

bool outside(const Item& item, const Room& room, const Room& paper, const Room& inside, const Room& block) {
    if (room.empty()) return false;
    // Notes and drawings may lie in the margin or over the title block: many sheets have a frame or a logo drawn there.
    const bool free = item.kind == Kind::Text || item.kind == Kind::Drawing || item.kind == Kind::Image || item.kind == Kind::Table;
    if (free) return !paper.grown(10'000).holds(room);
    return !inside.grown(10'000).holds(room) || (!block.empty() && block.grown(-10'000).meets(room));
}

Room blockOf(const Schematic& sheet) {
    const SchematicFrame block = titleBlockArea(sheet);
    if (block.maxX <= block.minX) return {};
    return roomOf(block);
}

// All things of a sheet outside its frame, by their places in itemsOf().
std::vector<int> outsideItems(const Schematic& sheet, const std::vector<Item>& items) {
    if (sheetSize(sheet.sheet).first <= 0) return {};
    const Room paper = roomOf(schematicFrame(sheet)), inside = insideOf(sheet), block = blockOf(sheet);
    std::vector<int> found;
    const Room all = roomOf(drawingBounds(sheet));
    if (all.empty() || (inside.holds(all) && (block.empty() || !block.meets(all)))) return found;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (outside(items[i], roomOf(sheet, items[i]), paper, inside, block)) found.push_back(static_cast<int>(i));
    }
    return found;
}

Point placeOf(const Schematic& sheet, const Item& item) {
    switch (item.kind) {
        case Kind::Symbol: return sheet.symbols[item.index].position;
        case Kind::Wire: return sheet.wires[item.index].a;
        case Kind::Label: return sheet.labels[item.index].at;
        case Kind::Text: return sheet.texts[item.index].at;
        case Kind::Drawing: return sheet.drawings[item.index].a;
        case Kind::Image: return sheet.images[item.index].at;
        case Kind::Table: return sheet.tables[item.index].at;
        case Kind::NoConnect: return sheet.noConnects[item.index];
        case Kind::Box: return sheet.boxes[item.index].position;
    }
    return {};
}

void moveAll(Schematic& sheet, Point by) {
    const auto move = [&](Point& at) { at = {at.x + by.x, at.y + by.y}; };
    for (SchSymbol& symbol : sheet.symbols) move(symbol.position);
    for (SchWire& wire : sheet.wires) move(wire.a), move(wire.b);
    for (SchLabel& label : sheet.labels) move(label.at);
    for (SchText& text : sheet.texts) move(text.at);
    for (SymbolGraphic& drawing : sheet.drawings) moveGraphic(drawing, by);
    for (SchImage& image : sheet.images) move(image.at);
    for (SchTable& table : sheet.tables) move(table.at);
    for (Point& at : sheet.noConnects) move(at);
    for (SchSheetBox& box : sheet.boxes) {
        move(box.position);
        for (SheetPin& pin : box.pins) move(pin.at);
    }
}

// The things of `from` that `chosen` says, moved by `by`, added to `to`.
void take(const Schematic& from, const std::vector<Item>& items, const std::vector<int>& chosen, Point by, Schematic& to) {
    Schematic part;
    for (int i : chosen) {
        const Item& item = items[static_cast<std::size_t>(i)];
        switch (item.kind) {
            case Kind::Symbol: part.symbols.push_back(from.symbols[item.index]); break;
            case Kind::Wire: part.wires.push_back(from.wires[item.index]); break;
            case Kind::Label: part.labels.push_back(from.labels[item.index]); break;
            case Kind::Text: part.texts.push_back(from.texts[item.index]); break;
            case Kind::Drawing: part.drawings.push_back(from.drawings[item.index]); break;
            case Kind::Image: part.images.push_back(from.images[item.index]); break;
            case Kind::Table: part.tables.push_back(from.tables[item.index]); break;
            case Kind::NoConnect: part.noConnects.push_back(from.noConnects[item.index]); break;
            case Kind::Box:
                part.boxes.push_back(from.boxes[item.index]);
                part.children.push_back(item.index < from.children.size() ? from.children[item.index] : Schematic{});
                break;
        }
    }
    moveAll(part, by);
    const auto append = [](auto& all, auto& more) { all.insert(all.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end())); };
    append(to.symbols, part.symbols);
    append(to.wires, part.wires);
    append(to.labels, part.labels);
    append(to.texts, part.texts);
    append(to.drawings, part.drawings);
    append(to.images, part.images);
    append(to.tables, part.tables);
    append(to.noConnects, part.noConnects);
    append(to.boxes, part.boxes);
    append(to.children, part.children);
}

// Sets that grow together.
struct Joined {
    std::vector<int> parent;
    explicit Joined(std::size_t count) : parent(count) { std::iota(parent.begin(), parent.end(), 0); }
    int root(int i) {
        while (parent[static_cast<std::size_t>(i)] != i) {
            parent[static_cast<std::size_t>(i)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(i)])];
            i = parent[static_cast<std::size_t>(i)];
        }
        return i;
    }
    void join(int a, int b) { parent[static_cast<std::size_t>(root(a))] = root(b); }
};

struct Block {
    std::vector<int> items;
    Room room;
};

bool touches(Point p, const SchWire& wire) {
    const auto [a, b] = std::pair{wire.a, wire.b};
    if (static_cast<double>(b.x - a.x) * static_cast<double>(p.y - a.y) != static_cast<double>(b.y - a.y) * static_cast<double>(p.x - a.x)) return false;
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) && p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

// What belongs together: joined by wires, or inside one drawn frame. `page` is the room of a paper: a drawn frame
// larger than that is no block of a circuit.
std::vector<Block> blocksOf(const Schematic& sheet, const std::vector<Item>& items, const std::vector<Room>& rooms, const Room& page) {
    Joined joined(items.size());
    // The places where a thing can be joined to others.
    std::vector<std::pair<Point, int>> places;
    std::vector<int> wires;
    std::map<std::string, int> boxNamed;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const int n = static_cast<int>(i);
        const std::size_t at = items[i].index;
        switch (items[i].kind) {
            case Kind::Symbol:
                for (const SymbolPin& pin : sheet.symbols[at].symbol.pins) places.push_back({pinPosition(sheet.symbols[at], pin), n});
                break;
            case Kind::Wire:
                wires.push_back(n);
                places.push_back({sheet.wires[at].a, n});
                places.push_back({sheet.wires[at].b, n});
                break;
            case Kind::Label: places.push_back({sheet.labels[at].at, n}); break;
            case Kind::NoConnect: places.push_back({sheet.noConnects[at], n}); break;
            case Kind::Box:
                for (const SheetPin& pin : sheet.boxes[at].pins) places.push_back({pin.at, n});
                boxNamed[sheet.boxes[at].name] = n;
                break;
            default: break;
        }
    }
    std::map<std::pair<Coord, Coord>, int> first;
    for (const auto& [at, n] : places) {
        const auto [known, added] = first.try_emplace({at.x, at.y}, n);
        if (!added) joined.join(n, known->second);
    }
    for (int n : wires) {
        const SchWire& wire = sheet.wires[items[static_cast<std::size_t>(n)].index];
        for (const auto& [at, other] : first) {
            if (touches({at.first, at.second}, wire)) joined.join(other, n);
        }
    }
    // A box that repeats another stays on the sheet of that one.
    for (const SchSheetBox& box : sheet.boxes) {
        const auto original = boxNamed.find(box.copyOf);
        if (!box.copyOf.empty() && original != boxNamed.end()) joined.join(boxNamed[box.name], original->second);
    }
    // What a drawn frame goes around.
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].kind != Kind::Drawing) continue;
        const SymbolGraphic::Kind kind = sheet.drawings[items[i].index].kind;
        if (kind != SymbolGraphic::Kind::Rect && kind != SymbolGraphic::Kind::Polygon && kind != SymbolGraphic::Kind::Circle) continue;
        if (rooms[i].width() > page.width() || rooms[i].height() > page.height()) continue;
        for (std::size_t other = 0; other < items.size(); ++other) {
            if (other != i && rooms[i].holds(rooms[other])) joined.join(static_cast<int>(other), static_cast<int>(i));
        }
    }
    const auto collect = [&] {
        std::map<int, Block> byRoot;
        for (std::size_t i = 0; i < items.size(); ++i) {
            Block& block = byRoot[joined.root(static_cast<int>(i))];
            block.items.push_back(static_cast<int>(i));
            block.room.add(rooms[i]);
        }
        std::vector<Block> blocks;
        for (auto& [root, block] : byRoot) blocks.push_back(std::move(block));
        return blocks;
    };
    // A note or a drawing on its own goes with the nearest block.
    std::vector<Block> blocks = collect();
    const auto electric = [&](const Block& block) {
        return std::any_of(block.items.begin(), block.items.end(), [&](int i) {
            const Kind kind = items[static_cast<std::size_t>(i)].kind;
            return kind == Kind::Symbol || kind == Kind::Wire || kind == Kind::Label || kind == Kind::Box;
        });
    };
    for (const Block& note : blocks) {
        if (electric(note)) continue;
        const Block* nearest = nullptr;
        double best = 10e6;
        for (const Block& block : blocks) {
            if (!electric(block)) continue;
            const double dx = std::max({block.room.minX - note.room.maxX, note.room.minX - block.room.maxX, 0.0});
            const double dy = std::max({block.room.minY - note.room.maxY, note.room.minY - block.room.maxY, 0.0});
            const double distance = std::hypot(dx, dy);
            if (distance < best) best = distance, nearest = &block;
        }
        if (nearest) joined.join(note.items.front(), nearest->items.front());
    }
    blocks = collect();
    // Blocks drawn into each other move as one, as long as one page holds them.
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t a = 0; a < blocks.size() && !changed; ++a) {
            for (std::size_t b = a + 1; b < blocks.size() && !changed; ++b) {
                if (!blocks[a].room.grown(1.27e6).meets(blocks[b].room.grown(1.27e6))) continue;
                Room both = blocks[a].room;
                both.add(blocks[b].room);
                if (both.width() > page.width() || both.height() > page.height()) continue;
                blocks[a].items.insert(blocks[a].items.end(), blocks[b].items.begin(), blocks[b].items.end());
                blocks[a].room = both;
                blocks.erase(blocks.begin() + static_cast<std::ptrdiff_t>(b));
                changed = true;
            }
        }
    }
    return blocks;
}

// A place for a room of this size among those taken: the highest there is, and the one furthest left at that height.
bool freePlace(double width, double height, const Room& inside, const std::vector<Room>& taken, double gap, Room& found) {
    std::vector<double> lefts = {inside.minX}, tops = {inside.maxY};
    for (const Room& room : taken) {
        lefts.push_back(room.maxX + gap);
        tops.push_back(room.minY - gap);
        tops.push_back(room.maxY);
    }
    std::sort(lefts.begin(), lefts.end());
    std::sort(tops.begin(), tops.end(), std::greater<>());
    for (double top : tops) {
        if (top > inside.maxY) continue;
        for (double left : lefts) {
            if (left < inside.minX) continue;
            const Room here{left, top - height, left + width, top};
            if (!inside.grown(1).holds(here)) continue;
            if (std::none_of(taken.begin(), taken.end(), [&](const Room& room) { return room.grown(gap - 1).meets(here); })) {
                found = here;
                return true;
            }
        }
    }
    return false;
}

struct Page {
    std::vector<int> blocks;
    std::vector<Room> rooms;  // where each block goes, on a sheet whose lower left corner is at 0, 0
    SheetInfo sheet;
};

constexpr double kEdge = 5.08e6;   // kept free along the border
constexpr double kBetween = 7.62e6;  // and between two blocks, for the references and values around the parts

// The room for drawing on a sheet of this paper at 0, 0, and its title block, which is taken.
std::pair<Room, std::vector<Room>> roomOnPaper(const Schematic& like, const SheetInfo& info) {
    Schematic page;
    page.frame = like.frame;
    page.sheet = info;
    page.sheet.origin = {};
    std::vector<Room> taken;
    const Room block = blockOf(page);
    if (!block.empty()) taken.push_back(block);
    return {insideOf(page).grown(-kEdge), taken};
}

// The smallest paper from A4 to A0, not smaller than the sheet's own, on which a block of this size goes.
bool paperFor(const Schematic& like, const Room& room, SheetInfo& info) {
    const double own = sheetSize(like.sheet).first * sheetSize(like.sheet).second;
    std::vector<SheetInfo> choices = {like.sheet};
    for (const char* name : {"A4", "A3", "A2", "A1", "A0"}) {
        SheetInfo next = like.sheet;
        next.paper = name;
        next.landscape = true;
        if (sheetSize(next).first * sheetSize(next).second > own) choices.push_back(next);
    }
    for (const SheetInfo& choice : choices) {
        const auto [inside, taken] = roomOnPaper(like, choice);
        Room at;
        if (freePlace(room.width(), room.height(), inside, taken, kEdge, at)) {
            info = choice;
            return true;
        }
    }
    return false;
}

using Nets = std::multiset<std::vector<std::pair<std::string, std::string>>>;

// The circuit as sets of pins, whatever the nets are called.
Nets circuitOf(const Schematic& root) {
    Nets nets;
    for (SchNet& net : findSchematicNets(root).nets) {
        std::sort(net.pins.begin(), net.pins.end());
        if (net.pins.size() > 1) nets.insert(std::move(net.pins));
    }
    return nets;
}

bool isBus(const std::string& name, const std::map<std::string, std::string>& aliases) { return aliases.count(name) || !busMembers(writeOutBusAliases(name, aliases)).empty(); }

// The names a sheet knows, with the members of its buses.
void addNames(const std::string& name, const std::map<std::string, std::string>& aliases, std::set<std::string>& names) {
    names.insert(name);
    for (const std::string& member : busMembers(writeOutBusAliases(name, aliases))) names.insert(member);
}

// What the parts of a sheet do with each of its nets, which says the way the arrow of its name points.
std::map<std::string, LabelShape> shapesOf(const Schematic& sheet) {
    std::map<std::string, LabelShape> shapes;
    std::map<std::string, std::vector<PinType>> types;
    std::map<std::pair<std::string, std::string>, PinType> typeOf;
    for (const SchSymbol& symbol : sheet.symbols) {
        for (const SymbolPin& pin : symbol.symbol.pins) typeOf[{symbol.reference, pin.number}] = pin.type;
    }
    for (const SchNet& net : findSchematicNets(sheet).nets) {
        for (const auto& pin : net.pins) {
            if (const auto type = typeOf.find(pin); type != typeOf.end()) types[net.name].push_back(type->second);
        }
    }
    for (const auto& [net, kinds] : types) {
        const auto has = [&](std::initializer_list<PinType> wanted) {
            return std::any_of(kinds.begin(), kinds.end(), [&](PinType kind) { return std::find(wanted.begin(), wanted.end(), kind) != wanted.end(); });
        };
        if (has({PinType::Bidirectional, PinType::TriState})) shapes[net] = LabelShape::Bidirectional;
        else if (has({PinType::Output, PinType::PowerOut, PinType::OpenCollector})) shapes[net] = LabelShape::Output;
        else if (has({PinType::Input, PinType::PowerIn})) shapes[net] = LabelShape::Input;
        else shapes[net] = LabelShape::Passive;
    }
    return shapes;
}

}  // namespace

OutsideFrame outsideFrame(const Schematic& sheet) {
    OutsideFrame result;
    const std::vector<Item> items = itemsOf(sheet);
    const std::vector<int> found = outsideItems(sheet, items);
    result.count = static_cast<int>(found.size());
    if (!found.empty()) result.first = placeOf(sheet, items[static_cast<std::size_t>(found.front())]);
    for (int i : found) {
        const Item& item = items[static_cast<std::size_t>(i)];
        if (item.kind != Kind::Symbol || sheet.symbols[item.index].symbol.power) continue;
        result.first = sheet.symbols[item.index].position;
        result.name = sheet.symbols[item.index].reference;
        break;
    }
    return result;
}

std::vector<SchProblem> outsideFrames(const Schematic& root) {
    std::vector<SchProblem> problems;
    for (const std::vector<int>& path : sheetPaths(root)) {
        const Schematic* sheet = root.sheetAt(path);
        if (!sheet) continue;
        const OutsideFrame out = outsideFrame(*sheet);
        if (out.count == 0) continue;
        problems.push_back({"outside_frame", "things outside the frame of the sheet: " + std::to_string(out.count) +
                                                 "; choose a larger paper or move them to a new sheet", out.first, sheetPathName(root, path)});
    }
    return problems;
}

void choosePaper(Schematic& sheet) {
    sheet.sheet.landscape = true;
    for (const char* name : {"A4", "A3", "A2", "A1", "A0"}) {
        sheet.sheet.paper = name;
        if (centreSheet(sheet)) return;
    }
}

void choosePapers(Schematic& root) {
    choosePaper(root);
    for (Schematic& child : root.children) choosePapers(child);
}

SheetSplit moveOutsideToNewSheets(Schematic& root, const std::vector<int>& path, const std::string& name) {
    SheetSplit result;
    Schematic* sheet = root.sheetAt(path);
    if (!sheet) {
        result.trouble = "there is no such sheet";
        return result;
    }
    // A drawing used more than once is one drawing: a part of it cannot go elsewhere on one of its sheets alone.
    std::set<std::string> outer;  // the pins of the box this sheet is behind: plain names inside are joined to them
    for (std::size_t depth = 1; depth <= path.size(); ++depth) {
        const Schematic* above = root.sheetAt(std::vector<int>(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(depth) - 1));
        const SchSheetBox& box = above->boxes[static_cast<std::size_t>(path[depth - 1])];
        const bool repeated = !box.copyOf.empty() || !box.drawing.empty() || std::any_of(above->boxes.begin(), above->boxes.end(), [&](const SchSheetBox& other) { return other.copyOf == box.name; });
        if (repeated) {
            result.trouble = "the sheet is used more than once";
            return result;
        }
        if (depth == path.size()) {
            for (const SheetPin& pin : box.pins) outer.insert(pin.name);
        }
    }
    const std::vector<Item> items = itemsOf(*sheet);
    std::vector<int> out = outsideItems(*sheet, items);
    if (out.empty()) {
        result.trouble = "everything is inside the frame";
        return result;
    }
    Schematic work = *sheet;
    if (out.size() == items.size()) {
        // The sheet lies beside its drawing.
        if (centreSheet(work)) {
            sheet->sheet = work.sheet;
            return result;
        }
        out = outsideItems(work, items);
    }

    std::vector<Room> rooms;
    for (const Item& item : items) rooms.push_back(roomOf(work, item));
    const auto [pageRoom, pageTaken] = roomOnPaper(work, work.sheet);
    std::vector<Block> blocks = blocksOf(work, items, rooms, pageRoom);
    // As they are read: rows of the height of a page, from left to right.
    const double top = roomOf(drawingBounds(work)).maxY;
    const auto order = [&](const Block& block) { return std::pair{std::floor((top - block.room.maxY) / pageRoom.height()), block.room.minX}; };
    std::stable_sort(blocks.begin(), blocks.end(), [&](const Block& a, const Block& b) { return order(a) < order(b); });
    const std::set<int> isOut(out.begin(), out.end());
    std::vector<bool> goes(blocks.size(), false);
    for (std::size_t b = 0; b < blocks.size(); ++b) {
        goes[b] = std::any_of(blocks[b].items.begin(), blocks[b].items.end(), [&](int i) { return isOut.count(i) > 0; });
    }

    // Names that are also those of power symbols join them everywhere: spelled as global names they do so from any sheet.
    std::set<std::string> powers;
    for (const SchSymbol& symbol : work.symbols) {
        if (symbol.symbol.power) powers.insert(symbol.value);
    }
    for (SchLabel& label : work.labels) {
        if (!label.global && !label.hierarchical && powers.count(label.net) && !outer.count(label.net)) label.global = true;
    }
    const std::map<std::string, std::string> aliases = busAliases(root);
    std::set<std::string> boxNames;
    for (const SchSheetBox& box : work.boxes) boxNames.insert(box.name);
    const Nets before = circuitOf(root);

    const std::vector<bool> atFirst = goes;
    // Names used on more sheets lead through pins of the boxes; when boxes with so many pins have no room, they are
    // written as global names instead and the boxes are small.
    bool byGlobalNames = false;
    for (;;) {
        if (std::none_of(goes.begin(), goes.end(), [](bool g) { return !g; }) && blocks.size() == 1) {
            result.trouble = "all of the drawing is wired together";
            return result;
        }
        // The blocks that go, on pages. As they lie now when one page holds them so.
        std::vector<Page> pages;
        Room together;
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (goes[b]) together.add(blocks[b].room);
        }
        Room at;
        if (freePlace(together.width(), together.height(), pageRoom, pageTaken, kEdge, at)) {
            Page page;
            page.sheet = work.sheet;
            for (std::size_t b = 0; b < blocks.size(); ++b) {
                if (!goes[b]) continue;
                page.blocks.push_back(static_cast<int>(b));
                page.rooms.push_back(blocks[b].room.moved(at.minX - together.minX, at.minY - together.minY));
            }
            pages.push_back(page);
        } else {
            for (std::size_t b = 0; b < blocks.size(); ++b) {
                if (!goes[b]) continue;
                const Room& room = blocks[b].room;
                if (!pages.empty()) {
                    auto [inside, taken] = roomOnPaper(work, pages.back().sheet);
                    taken.insert(taken.end(), pages.back().rooms.begin(), pages.back().rooms.end());
                    if (freePlace(room.width(), room.height(), inside, taken, kBetween, at)) {
                        pages.back().blocks.push_back(static_cast<int>(b));
                        pages.back().rooms.push_back(at);
                        continue;
                    }
                }
                Page page;
                if (!paperFor(work, room, page.sheet)) {
                    result.trouble = "a part of the drawing that is wired together is larger than A0";
                    return result;
                }
                const auto [inside, taken] = roomOnPaper(work, page.sheet);
                freePlace(room.width(), room.height(), inside, taken, kEdge, at);
                page.blocks.push_back(static_cast<int>(b));
                page.rooms.push_back(at);
                pages.push_back(page);
            }
        }

        // The sheet as it stays, and the new ones.
        Schematic stays;
        stays.sheet = work.sheet;
        stays.frame = work.frame;
        stays.busAliases = work.busAliases;
        std::vector<Schematic> made;
        std::vector<int> staying;
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (!goes[b]) staying.insert(staying.end(), blocks[b].items.begin(), blocks[b].items.end());
        }
        std::sort(staying.begin(), staying.end());
        take(work, items, staying, {}, stays);
        for (const Page& page : pages) {
            Schematic next;
            next.sheet = page.sheet;
            next.sheet.origin = {};
            next.frame = work.frame;
            for (std::size_t i = 0; i < page.blocks.size(); ++i) {
                const Block& block = blocks[static_cast<std::size_t>(page.blocks[i])];
                std::vector<int> own = block.items;
                std::sort(own.begin(), own.end());
                take(work, items, own, {snapped(page.rooms[i].minX - block.room.minX), snapped(page.rooms[i].minY - block.room.minY)}, next);
            }
            // In the middle of its sheet, unless it fills it so far that it only fits as it was laid.
            Schematic middle = next;
            if (centreSheet(middle) && drawingFitsSheet(middle)) next.sheet = middle.sheet;
            made.push_back(std::move(next));
        }

        // Which names each of them has. A plain or hierarchical name on two sides becomes a pin of the box.
        const auto namesOn = [&](const Schematic& one) {
            std::set<std::string> names;
            for (const SchLabel& label : one.labels) {
                if (!label.global) addNames(label.net, aliases, names);
            }
            return names;
        };
        std::vector<std::set<std::string>> names = {namesOn(stays)};
        for (const Schematic& one : made) names.push_back(namesOn(one));
        std::vector<SchSheetBox> boxes;
        std::set<std::string> globals;  // with the members of the buses
        std::vector<Schematic> stubs;  // the wires and names at the pins of each box, around a box at 0, 0
        for (std::size_t p = 0; p < made.size(); ++p) {
            Schematic& one = made[p];
            // What the parts of the page do with a net says which way its arrow points.
            const std::map<std::string, LabelShape> shapes = shapesOf(one);
            std::map<std::string, std::pair<LabelShape, bool>> pins;  // the shape, and whether it leads out of this sheet
            for (SchLabel& label : one.labels) {
                if (label.global) continue;
                const bool leadsOut = label.hierarchical || outer.count(label.net) > 0;
                bool shared = leadsOut;
                std::set<std::string> own;
                addNames(label.net, aliases, own);
                for (std::size_t other = 0; other < names.size() && !shared; ++other) {
                    if (other == p + 1) continue;
                    shared = std::any_of(own.begin(), own.end(), [&](const std::string& n) { return names[other].count(n) > 0; });
                }
                if (!shared) continue;
                const auto shape = shapes.find(label.net);
                const LabelShape way = label.hierarchical ? label.shape : shape != shapes.end() ? shape->second : LabelShape::Bidirectional;
                if (byGlobalNames && !leadsOut) {
                    label.global = true;
                    label.shape = way;
                    globals.insert(own.begin(), own.end());
                    continue;
                }
                pins.try_emplace(label.net, way, label.hierarchical);
                label.hierarchical = true;
                label.shape = pins[label.net].first;
            }
            // The flags of the names now shared are larger than the plain names were: moved in its frame, or a paper larger.
            if (!drawingFitsSheet(one) && !(centreSheet(one) && drawingFitsSheet(one))) {
                const double own = sheetSize(one.sheet).first * sheetSize(one.sheet).second;
                for (const char* paper : {"A4", "A3", "A2", "A1", "A0"}) {
                    SheetInfo next = one.sheet;
                    next.paper = paper;
                    next.landscape = true;
                    if (sheetSize(next).first * sheetSize(next).second <= own) continue;
                    one.sheet = next;
                    if (centreSheet(one) && drawingFitsSheet(one)) break;
                }
            }
            SchSheetBox box;
            for (int n = 2; box.name.empty(); ++n) {
                const std::string wanted = name + " " + std::to_string(n);
                if (boxNames.count(wanted) || std::any_of(boxes.begin(), boxes.end(), [&](const SchSheetBox& other) { return other.name == wanted; })) continue;
                box.name = wanted;
            }
            one.sheet.title = box.name;
            // Inputs to the left, everything else to the right; both sides about as long.
            std::vector<std::pair<std::string, std::pair<LabelShape, bool>>> left, right;
            for (const auto& pin : pins) (pin.second.first == LabelShape::Input ? left : right).push_back(pin);
            while (right.size() > left.size() + 1) left.push_back(right.back()), right.pop_back();
            while (left.size() > right.size() + 1) right.push_back(left.back()), left.pop_back();
            std::size_t longest = box.name.size() / 2;
            for (const auto& pin : pins) longest = std::max(longest, pin.first.size());
            box.width = std::max<Coord>(16, static_cast<Coord>(std::ceil(2.4 * static_cast<double>(longest)))) * kGrid;
            const Coord rows = static_cast<Coord>(std::max(left.size(), right.size()));
            box.height = std::max<Coord>(rows * 2 + 2, 6) * kGrid;
            Schematic stub;
            const auto put = [&](const auto& side, bool atLeft) {
                Coord y = box.height - 2 * kGrid;
                for (const auto& [net, what] : side) {
                    const Point pin{atLeft ? 0 : box.width, y}, end{atLeft ? -2 * kGrid : box.width + 2 * kGrid, y};
                    box.pins.push_back({net, pin, what.first});
                    stub.wires.push_back({pin, end, isBus(net, aliases)});
                    SchLabel label{net, end};
                    label.hierarchical = what.second;
                    label.shape = what.first;
                    label.rotation = atLeft ? 180 : 0;
                    stub.labels.push_back(label);
                    y -= 2 * kGrid;
                }
            };
            put(left, true);
            put(right, false);
            boxes.push_back(box);
            stubs.push_back(stub);
        }

        // Room for the boxes on the sheet.
        std::vector<Room> taken;
        const Room title = blockOf(stays);
        if (!title.empty()) taken.push_back(title);
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (!goes[b]) taken.push_back(blocks[b].room);
        }
        bool placed = true;
        for (std::size_t p = 0; p < boxes.size() && placed; ++p) {
            Schematic whole = stubs[p];
            whole.boxes.push_back(boxes[p]);
            const Room need = roomOf(drawingBounds(whole));
            placed = freePlace(need.width() + 2 * kGrid, need.height() + 2 * kGrid, insideOf(stays).grown(-kEdge), taken, kEdge, at);
            if (!placed) break;
            taken.push_back(at);
            const Point by{snapped(at.minX - need.minX) + kGrid, snapped(at.minY - need.minY) + kGrid};
            whole.children.push_back(made[p]);
            moveAll(whole, by);
            stays.wires.insert(stays.wires.end(), whole.wires.begin(), whole.wires.end());
            stays.labels.insert(stays.labels.end(), whole.labels.begin(), whole.labels.end());
            stays.boxes.push_back(whole.boxes.front());
            stays.children.resize(stays.boxes.size());
            stays.children.back() = std::move(made[p]);
        }
        if (!placed) {
            // No room: the last block still here goes too.
            std::size_t last = blocks.size();
            for (std::size_t b = 0; b < blocks.size(); ++b) {
                if (!goes[b]) last = b;
            }
            if (last == blocks.size() && !byGlobalNames) {
                byGlobalNames = true;
                goes = atFirst;
                continue;
            }
            if (last == blocks.size()) {
                result.trouble = "the boxes of the new sheets do not fit on this sheet";
                return result;
            }
            goes[last] = true;
            continue;
        }
        if (!globals.empty()) {
            // The other side of each of these names, on this sheet: the arrow says what this sheet does with the net.
            const std::map<std::string, LabelShape> here = shapesOf(stays);
            for (SchLabel& label : stays.labels) {
                if (label.global || label.hierarchical) continue;
                std::set<std::string> own;
                addNames(label.net, aliases, own);
                if (std::none_of(own.begin(), own.end(), [&](const std::string& n) { return globals.count(n) > 0; })) continue;
                label.global = true;
                if (const auto shape = here.find(label.net); shape != here.end()) label.shape = shape->second;
            }
        }
        Schematic changed = root;
        *changed.sheetAt(path) = stays;
        if (circuitOf(changed) != before) {
            result.trouble = "the nets would not stay the same";
            return result;
        }
        for (const SchSheetBox& box : boxes) result.sheets.push_back(box.name);
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (goes[b]) result.moved += static_cast<int>(blocks[b].items.size());
        }
        *sheet = std::move(stays);
        return result;
    }
}

}  // namespace ctrleda::io
