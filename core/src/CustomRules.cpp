#include "ctrleda/core/CustomRules.h"

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Length.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <set>
#include <stdexcept>

namespace ctrleda::core {

namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct Value {
    bool known = false, isText = false;
    double number = 0;
    std::string text;
    static Value of(double n) { return {true, false, n, {}}; }
    static Value of(bool b) { return {true, false, b ? 1.0 : 0.0, {}}; }
    static Value of(const std::string& t) { return {true, true, 0, t}; }
    bool truth() const { return known && (isText ? !text.empty() : number != 0); }
};

// A length, an angle or a time with its unit, as nm, degrees or ps; without a unit as it is.
bool measured(const std::string& word, double& value, bool* time = nullptr) {
    std::size_t end = 0;
    std::string number = word;
    try {
        value = std::stod(number, &end);
    } catch (const std::exception&) {
        return false;
    }
    const std::string unit = lower(word.substr(end));
    if (unit.empty() || unit == "deg") return true;
    if (unit == "mm") value *= 1e6;
    else if (unit == "um") value *= 1e3;
    else if (unit == "mil" || unit == "mils" || unit == "th") value *= 25400;
    else if (unit == "in" || unit == "\"") value *= 25.4e6;
    else if (unit == "cm") value *= 1e7;
    else if (unit == "ps") { if (time) *time = true; }
    else if (unit == "ns") { value *= 1000; if (time) *time = true; }
    else return false;
    return true;
}

}  // namespace

// A condition as a tree.
struct RuleTest {
    enum class Op { Constant, Property, Call, Not, Minus, And, Or, Equal, NotEqual, Less, LessEqual, More, MoreEqual, Add, Subtract, Times, Over };
    Op op = Op::Constant;
    Value value;
    char item = 'A';           // Property and Call: A, B, or L for the layer
    std::string name;          // of the property or the function
    std::vector<RuleTest> parts;
};

namespace {

class TestReader {
public:
    explicit TestReader(const std::string& text) : m_text(text) {}
    RuleTest read() {
        RuleTest test = either();
        blank();
        if (m_at < m_text.size()) fail("unexpected '" + m_text.substr(m_at, 12) + "'");
        return test;
    }

private:
    const std::string& m_text;
    std::size_t m_at = 0;
    int m_deep = 0;

    [[noreturn]] void fail(const std::string& why) const { throw std::runtime_error("the condition \"" + m_text + "\": " + why); }
    void blank() {
        while (m_at < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_at]))) ++m_at;
    }
    bool take(const char* what) {
        blank();
        const std::string word(what);
        if (m_text.compare(m_at, word.size(), word) != 0) return false;
        m_at += word.size();
        return true;
    }
    static RuleTest made(RuleTest::Op op, RuleTest a, RuleTest b) {
        RuleTest test;
        test.op = op;
        test.parts.push_back(std::move(a));
        test.parts.push_back(std::move(b));
        return test;
    }
    RuleTest either() {
        RuleTest left = both();
        while (take("||")) left = made(RuleTest::Op::Or, std::move(left), both());
        return left;
    }
    RuleTest both() {
        RuleTest left = compared();
        while (take("&&")) left = made(RuleTest::Op::And, std::move(left), compared());
        return left;
    }
    RuleTest compared() {
        RuleTest left = sum();
        for (const auto& [sign, op] : {std::pair{"==", RuleTest::Op::Equal}, {"!=", RuleTest::Op::NotEqual}, {"<=", RuleTest::Op::LessEqual},
                                       {">=", RuleTest::Op::MoreEqual}, {"<", RuleTest::Op::Less}, {">", RuleTest::Op::More}}) {
            if (take(sign)) return made(op, std::move(left), sum());
        }
        return left;
    }
    RuleTest sum() {
        RuleTest left = product();
        for (;;) {
            if (take("+")) left = made(RuleTest::Op::Add, std::move(left), product());
            else if (take("-")) left = made(RuleTest::Op::Subtract, std::move(left), product());
            else return left;
        }
    }
    RuleTest product() {
        RuleTest left = single();
        for (;;) {
            if (take("*")) left = made(RuleTest::Op::Times, std::move(left), single());
            else if (take("/")) left = made(RuleTest::Op::Over, std::move(left), single());
            else return left;
        }
    }
    std::string word() {
        std::string out;
        while (m_at < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_at])) || m_text[m_at] == '_')) out += m_text[m_at++];
        return out;
    }
    RuleTest single() {
        if (++m_deep > 200) fail("too deep");
        struct Leave { int& deep; ~Leave() { --deep; } } leave{m_deep};
        blank();
        if (m_at >= m_text.size()) fail("something is missing at its end");
        RuleTest test;
        const char c = m_text[m_at];
        if (c == '!' && m_text.compare(m_at, 2, "!=") != 0) {
            ++m_at;
            test.op = RuleTest::Op::Not;
            test.parts.push_back(single());
            return test;
        }
        if (c == '-') {
            ++m_at;
            test.op = RuleTest::Op::Minus;
            test.parts.push_back(single());
            return test;
        }
        if (c == '(') {
            ++m_at;
            test = either();
            if (!take(")")) fail("a ) is missing");
            return test;
        }
        if (c == '\'' || c == '"') {
            const std::size_t end = m_text.find(c, m_at + 1);
            // A quote that is not closed goes to the end, as KiCad reads it.
            test.value = Value::of(m_text.substr(m_at + 1, end == std::string::npos ? end : end - m_at - 1));
            m_at = end == std::string::npos ? m_text.size() : end + 1;
            return test;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
            std::string number;
            while (m_at < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_at])) || m_text[m_at] == '.')) number += m_text[m_at++];
            // "2 mm": the unit after a blank.
            const std::size_t before = m_at;
            blank();
            const std::string unit = word();
            double value = 0;
            if (!unit.empty() && measured(number + unit, value)) {
                test.value = Value::of(value);
                return test;
            }
            m_at = before;
            if (!measured(number, value)) fail("'" + number + "' is no number with a unit (mm, mil, in, um)");
            test.value = Value::of(value);
            return test;
        }
        const std::string head = word();
        if (head.empty()) fail("unexpected '" + m_text.substr(m_at, 12) + "'");
        if (lower(head) == "null" || lower(head) == "undefined") return test;   // a constant that is not known
        if (head == "L") {
            test.op = RuleTest::Op::Property;
            test.item = 'L';
            return test;
        }
        test.item = head == "B" ? 'B' : 'A';
        const bool named = head == "A" || head == "B" || head == "AB";
        if (named && !take(".")) fail("after " + head + " a . and a property are missing");
        test.name = named ? word() : head;
        if (test.name.empty()) fail("after " + head + ". a property is missing");
        if (take("(")) {
            test.op = RuleTest::Op::Call;
            if (head == "AB") test.item = 'A';
            if (!take(")")) {
                do test.parts.push_back(either()); while (take(","));
                if (!take(")")) fail("a ) is missing");
            }
            static const std::set<std::string> known = {"intersectscourtyard", "insidecourtyard", "intersectsfrontcourtyard", "insidefrontcourtyard", "intersectsbackcourtyard",
                "insidebackcourtyard", "intersectsarea", "insidearea", "enclosedbyarea", "memberof", "memberofgroup", "memberoffootprint", "memberofsheet", "existsonlayer", "isplated",
                "intersectskeepout", "isstackedvia", "memberofsheetorchildren", "indiffpair", "iscoupleddiffpair", "isblindburiedvia", "isblindvia", "isburiedvia", "ismicrovia", "hasnetclass", "innetchain", "hasnetchain", "innetchainclass", "hascomponentclass", "hasexactnetclass", "getfield", "fromto"};
            if (!known.count(lower(test.name))) fail("there is no function " + test.name);
            return test;
        }
        if (!named) fail("unknown word '" + head + "'");
        test.op = RuleTest::Op::Property;
        return test;
    }
};

// ---- what the items answer ------------------------------------------------------------------------------------------

struct Asked {
    const Board& board;
    const RuleItem* a;
    const RuleItem* b;
    int layer;
};

const Footprint* footprintOf(const Board& board, const RuleItem& item) {
    const bool of = item.kind == RuleItem::Kind::Pad || item.kind == RuleItem::Kind::Footprint ||
                    ((item.kind == RuleItem::Kind::Text || item.kind == RuleItem::Kind::Graphic || item.kind == RuleItem::Kind::Hole) && item.index >= 0);
    return of && item.index >= 0 && item.index < static_cast<int>(board.footprints.size()) ? &board.footprints[static_cast<std::size_t>(item.index)] : nullptr;
}

Value property(const Board& board, const RuleItem& item, const std::string& given) {
    using Kind = RuleItem::Kind;
    std::string name = lower(given);
    std::replace(name.begin(), name.end(), ' ', '_');
    const Footprint* footprint = footprintOf(board, item);
    const Pad* pad = item.kind == Kind::Pad && footprint ? &footprint->pads[static_cast<std::size_t>(item.padIndex)] : nullptr;
    const Via* via = item.kind == Kind::Via ? &board.vias[static_cast<std::size_t>(item.index)] : nullptr;
    const Track* track = item.kind == Kind::Track ? &board.tracks[static_cast<std::size_t>(item.index)] : nullptr;
    const Zone* zone = item.kind == Kind::Zone ? &board.zones[static_cast<std::size_t>(item.index)] : nullptr;
    const auto length = [](Coord c) { return Value::of(static_cast<double>(c)); };
    if (name == "component_class" || name == "componentclass") {
        std::string all;
        if (footprint) for (const std::string& one : partClassesOf(board, item.index)) all += (all.empty() ? "" : ",") + one;
        return Value::of(all);
    }
    if (name == "type") {
        switch (item.kind) {
            case Kind::Track: return Value::of(std::string(track && track->drawing ? "Graphic" : track && track->bow != 0 ? "Arc" : "Track"));
            case Kind::Via: return Value::of(std::string("Via"));
            case Kind::Pad: return Value::of(std::string("Pad"));
            case Kind::Zone: return Value::of(std::string("Zone"));
            case Kind::Footprint: return Value::of(std::string("Footprint"));
            case Kind::Text: return Value::of(std::string("Text"));
            case Kind::Graphic: return Value::of(std::string("Graphic"));
            case Kind::Hole: return Value::of(std::string("Hole"));
            case Kind::None: return {};
        }
    }
    const bool copper = track || via || pad || zone;
    if (name == "netname" || name == "net_name") return copper && item.net >= 0 ? Value::of(board.nets[static_cast<std::size_t>(item.net)].name) : Value{};
    if (name == "net") return copper ? Value::of(static_cast<double>(item.net)) : Value{};
    if (name == "netclass" || name == "net_class") {
        if (!copper) return {};
        const NetClass* netClass = board.classOf(item.net);
        return Value::of(netClass ? netClass->name : std::string("Default"));
    }
    if (name == "layer") {
        if (track) return Value::of(board.layerName(track->layer));
        if (zone) return Value::of(board.layerName(zone->layer));
        if (footprint && !item.graphic) return Value::of(board.layerName(footprint->side == Side::Back ? board.copperLayers - 1 : 0));
        if (item.graphic) return Value::of(drawLayerName(item.graphic->layer, footprint ? onBack(*footprint, *item.graphic) : item.graphic->back));
        return {};
    }
    if (name == "locked") return track ? Value::of(track->locked) : via ? Value::of(via->locked) : footprint ? Value::of(footprint->locked) : Value{};
    if (track) {
        if (name == "width") return length(track->width);
        if (name == "length") return Value::of(trackLength(*track));
        if (name == "start_x") return length(track->a.x);
        if (name == "start_y") return length(track->a.y);
        if (name == "end_x") return length(track->b.x);
        if (name == "end_y") return length(track->b.y);
    }
    if (via) {
        if (name == "via_type") return Value::of(std::string(viaIsThrough(board, *via) ? "Through" : viaIsMicro(board, *via) ? "Micro" :
                                                             viaFirstLayer(board, *via) > 0 && viaLastLayer(board, *via) < board.copperLayers - 1 ? "Buried" : "Blind"));
        if (name == "diameter" || name == "width") return length(via->diameter);
        if (name == "hole" || name == "hole_size_x" || name == "drill") return length(via->drill);
        if (name == "layer_top") return Value::of(board.layerName(viaFirstLayer(board, *via)));
        if (name == "layer_bottom") return Value::of(board.layerName(viaLastLayer(board, *via)));
        if (name == "position_x") return length(via->position.x);
        if (name == "position_y") return length(via->position.y);
    }
    if (pad) {
        if (name == "pad_type") return Value::of(std::string(pad->type == PadType::ThroughHole ? "Through-hole" : pad->type == PadType::Mechanical ? "NPTH, mechanical" : "SMD"));
        if (name == "pad_shape") return Value::of(std::string(pad->shape == PadShape::Circle ? "Circle" : pad->shape == PadShape::Rect ? "Rectangle" : pad->shape == PadShape::Oval ? "Oval"
                                                              : pad->shape == PadShape::RoundRect ? "Rounded rectangle" : "Custom"));
        if (name == "pad_number" || name == "number") return Value::of(pad->name);
        if (name == "size_x") return length(pad->width);
        if (name == "size_y") return length(pad->height);
        if (name == "hole_size_x") return length(pad->drill);
        if (name == "hole_size_y") return length(pad->drillHeight > 0 ? pad->drillHeight : pad->drill);
        if (name == "parent" || name == "reference") return Value::of(footprint->reference);
    }
    if (zone) {
        if (name == "name") return Value::of(zone->name);
        if (name == "priority") return Value::of(static_cast<double>(zone->priority));
        if (name == "min_width") return length(zone->minWidth);
    }
    if (item.graphic) {
        if (name == "text") return Value::of(item.text);
        if (name == "text_height" || name == "height") return length(item.graphic->size);
        if (name == "text_thickness" || name == "thickness") return length(textPenWidth(*item.graphic));
        if (name == "line_width") return length(item.graphic->width);
    }
    if (footprint) {
        if (name == "reference" || name == "reference_designator") return Value::of(footprint->reference);
        if (name == "value") return Value::of(footprint->value);
        if (name == "library_link" || name == "library_identifier" || name == "footprint") return Value::of(footprint->name);
        if (name == "orientation") {
            double turn = std::fmod(footprint->rotation, 360.0);
            return Value::of(turn < 0 ? turn + 360 : turn);
        }
        if (name == "do_not_populate") return Value::of(footprint->doNotPlace);
        if (name == "position_x") return length(footprint->position.x);
        if (name == "position_y") return length(footprint->position.y);
        for (const auto& [field, text] : footprint->fields) {
            std::string known = lower(field);
            std::replace(known.begin(), known.end(), ' ', '_');
            if (known == name) return Value::of(text);
        }
    }
    return {};
}

// The things of `item` against a closed shape: wholly inside, or only partly.
bool against(const RuleItem& item, const std::vector<Point>& ring, bool wholly) {
    if (ring.size() < 3) return false;
    const Vec2 low = item.shape.min(), high = item.shape.max();
    const Vec2 middle{(low.x + high.x) / 2, (low.y + high.y) / 2};
    double nearest = 1e300;
    for (std::size_t e = 0; e < ring.size(); ++e) {
        nearest = std::min(nearest, distance(item.shape, Shape::capsule(toVec(ring[e]), toVec(ring[(e + 1) % ring.size()]), 0)));
    }
    const Vec2 probe = item.shape.kind == Shape::Kind::Capsule ? item.shape.a : item.shape.kind == Shape::Kind::Polygon && !item.shape.points.empty() ? item.shape.points[0] : middle;
    const bool in = insidePolygon(probe, ring);
    return wholly ? in && nearest > 0 : in || nearest <= 0;
}

std::vector<std::pair<std::vector<Point>, int>> areasNamed(const Board& board, const std::string& name) {
    std::vector<std::pair<std::vector<Point>, int>> found;
    for (const RuleArea& area : board.ruleAreas) {
        if (matchesPattern(area.name, name)) found.push_back({area.outline, area.layer});
    }
    for (const Zone& zone : board.zones) {
        if (!zone.name.empty() && matchesPattern(zone.name, name)) found.push_back({zone.outline.empty() ? board.outline : zone.outline, zone.layer});
    }
    return found;
}

// The courtyard of a footprint on one side as a ring: the box around what is drawn of it.
std::vector<Point> courtyardRing(const Board& board, const Footprint& footprint, bool back) {
    Coord minX = 0, minY = 0, maxX = -1, maxY = -1;
    bool any = false;
    const auto include = [&](Point p) {
        if (!any) minX = maxX = p.x, minY = maxY = p.y, any = true;
        minX = std::min(minX, p.x), maxX = std::max(maxX, p.x), minY = std::min(minY, p.y), maxY = std::max(maxY, p.y);
    };
    for (const FootprintGraphic& graphic : footprint.graphics) {
        if (graphic.layer != DrawLayer::Courtyard || onBack(footprint, graphic) != back) continue;
        if (graphic.kind == FootprintGraphic::Kind::Circle) {
            include({graphic.a.x - graphic.radius, graphic.a.y - graphic.radius}), include({graphic.a.x + graphic.radius, graphic.a.y + graphic.radius});
        } else if (graphic.kind == FootprintGraphic::Kind::Polygon) {
            for (Point p : graphic.points) include(p);
        } else {
            include(graphic.a), include(graphic.b);
        }
    }
    (void)board;
    if (!any) return {};
    std::vector<Point> ring;
    for (Point p : {Point{minX, minY}, Point{maxX, minY}, Point{maxX, maxY}, Point{minX, maxY}}) ring.push_back(footprintPoint(footprint, p));
    return ring;
}

bool footprintNamed(const Footprint& footprint, const std::string& pattern) {
    return matchesPattern(footprint.reference, pattern) || matchesPattern(footprint.name, pattern);
}

// The sheets on which the parts of the schematic are, by reference: "power/buck".
void sheetsOf(const Schematic& sheet, const std::string& path, const std::string& reference, std::string& found) {
    for (const SchSymbol& symbol : sheet.symbols) {
        if (symbol.reference == reference) found = path;
    }
    for (std::size_t i = 0; i < std::min(sheet.children.size(), sheet.boxes.size()); ++i) {
        sheetsOf(sheet.children[i], path.empty() ? sheet.boxes[i].name : path + "/" + sheet.boxes[i].name, reference, found);
    }
}

Value call(const Asked& asked, const RuleTest& test, const RuleItem& item, const std::vector<Value>& given) {
    const Board& board = asked.board;
    const std::string name = lower(test.name);
    const std::string first = !given.empty() && given[0].isText ? given[0].text : std::string();
    const RuleItem* other = &item == asked.a ? asked.b : asked.a;
    if (name == "isplated") {
        if (item.kind == RuleItem::Kind::Via) return Value::of(true);
        const Footprint* footprint = footprintOf(board, item);
        return Value::of(item.kind == RuleItem::Kind::Pad && footprint && footprint->pads[static_cast<std::size_t>(item.padIndex)].type == PadType::ThroughHole);
    }
    if (item.kind == RuleItem::Kind::Via && (name == "isblindburiedvia" || name == "isblindvia" || name == "isburiedvia" || name == "ismicrovia")) {
        const std::string kind = property(board, item, "Via_Type").text;
        return Value::of(name == "ismicrovia" ? kind == "Micro" : name == "isblindvia" ? kind == "Blind" : name == "isburiedvia" ? kind == "Buried" : kind == "Blind" || kind == "Buried");
    }
    if (name == "hasnetclass" || name == "hasexactnetclass") {
        const Value is = property(board, item, "NetClass");
        return Value::of(is.known && (name == "hasnetclass" ? board.inClass(item.net, first) : matchesPattern(is.text, first)));
    }
    if (name == "innetchain" || name == "hasnetchain" || name == "innetchainclass") {
        const NetChain* chain = item.net > 0 ? board.chainOf(item.net) : nullptr;
        if (!chain) return Value::of(false);
        return Value::of(name == "hasnetchain" || matchesPattern(name == "innetchain" ? chain->name : chain->kind, first));
    }
    if (name == "getfield") return property(board, item, first);
    if (name == "hascomponentclass") {
        const Footprint* footprint = footprintOf(board, item);
        if (!footprint) return Value::of(false);
        const std::set<std::string> classes = partClassesOf(board, item.index);
        return Value::of(std::any_of(classes.begin(), classes.end(), [&](const std::string& one) { return matchesPattern(one, first); }));
    }
    if (name == "existsonlayer") {
        const int layer = board.findLayer(first);
        if (item.kind == RuleItem::Kind::Via) return Value::of(layer >= 0 && viaOnLayer(board, board.vias[static_cast<std::size_t>(item.index)], layer));
        if (item.kind == RuleItem::Kind::Pad && item.layer < 0) return Value::of(layer >= 0);
        const Value on = property(board, item, "Layer");
        if (item.kind == RuleItem::Kind::Pad) return Value::of(layer == item.layer);
        return Value::of(on.known && matchesPattern(on.text, first));
    }
    if (name == "indiffpair" || name == "iscoupleddiffpair") {
        for (const DiffPair& pair : findDiffPairs(board)) {
            const bool mine = pair.positive == item.net || pair.negative == item.net;
            if (!mine || item.net <= 0) continue;
            if (name == "indiffpair") return Value::of(matchesPattern(pair.name, first) || matchesPattern(board.nets[static_cast<std::size_t>(item.net)].name, first));
            return Value::of(other && other->net != item.net && (pair.positive == other->net || pair.negative == other->net));
        }
        return Value::of(false);
    }
    if (name == "memberoffootprint") {
        const Footprint* footprint = footprintOf(board, item);
        return Value::of(footprint && footprintNamed(*footprint, first));
    }
    if (name == "isstackedvia") {
        // A micro via with another one on it at the same place.
        if (item.kind != RuleItem::Kind::Via) return Value::of(false);
        const Via& via = board.vias[static_cast<std::size_t>(item.index)];
        return Value::of(viaIsMicro(board, via) && std::any_of(board.vias.begin(), board.vias.end(), [&](const Via& one) {
            return &one != &via && one.position == via.position && viaIsMicro(board, one) &&
                   (viaFirstLayer(board, one) == viaLastLayer(board, via) || viaLastLayer(board, one) == viaFirstLayer(board, via));
        }));
    }
    if (name == "intersectskeepout") {
        for (const Keepout& keepout : board.keepouts) {   // they have no names here: any of them
            if (keepout.layer >= 0 && item.layer >= 0 && keepout.layer != item.layer) continue;
            if (keepout.outline.size() >= 3 && against(item, keepout.outline, false)) return Value::of(true);
        }
        return Value::of(false);
    }
    if (name == "memberofsheet" || name == "memberofsheetorchildren") {
        const Footprint* footprint = footprintOf(board, item);
        if (!footprint) return Value::of(false);
        std::string sheet;
        sheetsOf(board.schematic, "", footprint->reference, sheet);
        const std::string wanted = !first.empty() && first[0] == '/' ? first.substr(1) : first;
        const std::string named = !wanted.empty() && wanted.back() == '/' ? wanted.substr(0, wanted.size() - 1) : wanted;
        return Value::of(matchesPattern(sheet, named) || (name == "memberofsheetorchildren" && (named.empty() || matchesPattern(sheet, named + "/*"))));
    }
    if (name == "memberof" || name == "memberofgroup") {
        int group = 0;
        const Footprint* footprint = footprintOf(board, item);
        if (footprint) group = footprint->group;
        if (item.kind == RuleItem::Kind::Track) group = board.tracks[static_cast<std::size_t>(item.index)].group;
        if (item.kind == RuleItem::Kind::Via) group = board.vias[static_cast<std::size_t>(item.index)].group;
        if (item.kind == RuleItem::Kind::Zone) group = board.zones[static_cast<std::size_t>(item.index)].group;
        for (int guard = 0; group > 0 && guard < 50; ++guard) {
            if (matchesPattern(std::to_string(group), first)) return Value::of(true);
            const auto parent = board.groupParents.find(group);
            group = parent == board.groupParents.end() ? 0 : parent->second;
        }
        return Value::of(false);
    }
    if (name == "intersectsarea" || name == "insidearea" || name == "enclosedbyarea") {
        // Of itself a pour is not asked.
        for (const auto& [ring, layer] : areasNamed(board, first)) {
            if (layer >= 0 && item.layer >= 0 && layer != item.layer) continue;
            if (item.kind == RuleItem::Kind::Zone && board.zones[static_cast<std::size_t>(item.index)].name == first) continue;
            if (against(item, ring, name == "enclosedbyarea")) return Value::of(true);
        }
        return Value::of(false);
    }
    if (name.find("courtyard") != std::string::npos) {
        const bool front = name.find("back") == std::string::npos, back = name.find("front") == std::string::npos;
        for (const Footprint& footprint : board.footprints) {
            if (!footprintNamed(footprint, first)) continue;
            if ((front && against(item, courtyardRing(board, footprint, false), false)) || (back && against(item, courtyardRing(board, footprint, true), false))) return Value::of(true);
        }
        return Value::of(false);
    }
    if (name == "fromto" && given.size() == 2) {
        // The net goes from a pad to a pad: "U1-3", "U2-*".
        const auto on = [&](const std::string& pattern) {
            for (const Footprint& footprint : board.footprints) {
                for (const Pad& pad : footprint.pads) {
                    if (pad.net == item.net && item.net > 0 && matchesPattern(footprint.reference + "-" + pad.name, pattern)) return true;
                }
            }
            return false;
        };
        return Value::of(given[0].isText && given[1].isText && on(given[0].text) && on(given[1].text));
    }
    return {};
}

Value worked(const Asked& asked, const RuleTest& test) {
    using Op = RuleTest::Op;
    const auto itemOf = [&](char which) { return which == 'B' ? asked.b : asked.a; };
    switch (test.op) {
        case Op::Constant: return test.value;
        case Op::Property: {
            if (test.item == 'L') return asked.layer >= 0 ? Value::of(asked.board.layerName(asked.layer)) : Value{};
            const RuleItem* item = itemOf(test.item);
            return item ? property(asked.board, *item, test.name) : Value{};
        }
        case Op::Call: {
            const RuleItem* item = itemOf(test.item);
            if (!item) return Value::of(false);
            std::vector<Value> given;
            for (const RuleTest& part : test.parts) given.push_back(worked(asked, part));
            return call(asked, test, *item, given);
        }
        case Op::Not: return Value::of(!worked(asked, test.parts[0]).truth());
        case Op::Minus: {
            const Value v = worked(asked, test.parts[0]);
            return v.known && !v.isText ? Value::of(-v.number) : Value{};
        }
        case Op::And: return Value::of(worked(asked, test.parts[0]).truth() && worked(asked, test.parts[1]).truth());
        case Op::Or: return Value::of(worked(asked, test.parts[0]).truth() || worked(asked, test.parts[1]).truth());
        default: break;
    }
    const Value a = worked(asked, test.parts[0]), b = worked(asked, test.parts[1]);
    if (test.op == Op::Equal || test.op == Op::NotEqual) {
        bool same = false;
        // Something that does not have the property is not equal to a text; to nothing it is.
        if (!a.known || !b.known) {
            if (!a.known && !b.known) same = true;
            else if (test.op == Op::NotEqual && ((!a.known && test.parts[0].op != Op::Constant && !itemOf(test.parts[0].item)) ||
                                                 (!b.known && test.parts[1].op != Op::Constant && !itemOf(test.parts[1].item)))) return Value::of(false);
        } else if (a.isText != b.isText) {
            // 'true' written as a text.
            const Value& text = a.isText ? a : b;
            const Value& number = a.isText ? b : a;
            same = (lower(text.text) == "true" && number.number != 0) || (lower(text.text) == "false" && number.number == 0);
        } else {
            same = a.isText ? matchesPattern(a.text, b.text) || matchesPattern(b.text, a.text) : std::abs(a.number - b.number) < 0.5;
        }
        return Value::of(same == (test.op == Op::Equal));
    }
    if (!a.known || !b.known || a.isText || b.isText) return {};
    switch (test.op) {
        case Op::Less: return Value::of(a.number < b.number);
        case Op::LessEqual: return Value::of(a.number <= b.number);
        case Op::More: return Value::of(a.number > b.number);
        case Op::MoreEqual: return Value::of(a.number >= b.number);
        case Op::Add: return Value::of(a.number + b.number);
        case Op::Subtract: return Value::of(a.number - b.number);
        case Op::Times: return Value::of(a.number * b.number);
        case Op::Over: return b.number != 0 ? Value::of(a.number / b.number) : Value{};
        default: return {};
    }
}

// ---- the file -------------------------------------------------------------------------------------------------------

struct List {
    std::string word;          // an atom; empty for a list
    bool quoted = false;
    bool isList = false;
    int line = 1;
    std::vector<List> parts;
    const std::string& head() const { static const std::string none; return parts.empty() ? none : parts[0].word; }
};

std::vector<List> listsOf(const std::string& text) {
    std::vector<List> top;
    std::vector<List> open;
    int line = 1;
    const auto fail = [&](const std::string& why) { throw std::runtime_error("line " + std::to_string(line) + ": " + why); };
    const auto put = [&](List list) {
        if (open.empty()) {
            if (!list.isList) fail("'" + list.word + "' stands outside a rule");
            top.push_back(std::move(list));
        } else {
            open.back().parts.push_back(std::move(list));
        }
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') ++line;
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        if (c == '#') {
            while (i + 1 < text.size() && text[i + 1] != '\n') ++i;
        } else if (c == '(') {
            if (open.size() > 50) fail("lists nested too deep");
            List list;
            list.isList = true;
            list.line = line;
            open.push_back(std::move(list));
        } else if (c == ')') {
            if (open.empty()) fail("a ) too many");
            List done = std::move(open.back());
            open.pop_back();
            put(std::move(done));
        } else if (c == '"') {
            List atom;
            atom.quoted = true;
            atom.line = line;
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\' && i + 1 < text.size()) ++i;
                if (text[i] == '\n') ++line;
                atom.word += text[i];
            }
            if (i >= text.size()) fail("a quote is not closed");
            put(std::move(atom));
        } else {
            List atom;
            atom.line = line;
            while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '(' && text[i] != ')') atom.word += text[i++];
            --i;
            put(std::move(atom));
        }
    }
    if (!open.empty()) {
        line = open.back().line;
        fail("the list that begins here is not closed");
    }
    return top;
}

bool onLayer(const Board& board, const std::string& wanted, int layer, const RuleItem& a) {
    if (wanted.empty()) return true;
    const int on = layer >= 0 ? layer : a.layer;
    if (wanted == "outer") return on < 0 || on == 0 || on == board.copperLayers - 1;
    if (wanted == "inner") return on < 0 || (on > 0 && on < board.copperLayers - 1);
    if (a.graphic) return matchesPattern(property(board, a, "Layer").text, wanted);
    return on < 0 || matchesPattern(board.layerName(on), wanted);
}

}  // namespace

const std::vector<ConstraintType>& constraintTypes() {
    using V = ConstraintType::Value;
    static const std::vector<ConstraintType> types = {
        {"clearance", "Gap between copper of different nets", V::Length, true, false, false, true},
        {"creepage", "Way along the surface between copper of different nets, around cutouts", V::Length, true, false, false, true},
        {"physical_clearance", "Gap between any two things, of one net too", V::Length, true, false, false, true},
        {"physical_hole_clearance", "Gap between anything and a hole", V::Length, true, false, false, true},
        {"edge_clearance", "Copper to the board edge", V::Length, true, false, false, false},
        {"hole_clearance", "Copper to a hole of another net", V::Length, true, false, false, true},
        {"hole_to_hole", "Wall between two drilled holes", V::Length, true, false, false, true},
        {"courtyard_clearance", "Room between the courtyards of two parts", V::Length, true, false, false, true},
        {"silk_clearance", "Silkscreen to a pad", V::Length, true, false, false, true},
        {"track_width", "Width of a track", V::Length, true, true, true, false},
        {"track_angle", "Angle between two tracks that meet", V::Angle, true, true, true, false},
        {"track_segment_length", "Length of one piece of a track", V::Length, true, false, true, false},
        {"connection_width", "Narrowest place of poured copper", V::Length, true, false, false, false},
        {"via_diameter", "Diameter of a via", V::Length, true, true, true, false},
        {"via_count", "Number of vias of a net", V::Count, false, false, true, false},
        {"via_dangling", "Vias that join nothing are allowed", V::Items, false, false, false, false},
        {"annular_width", "Copper ring around a hole", V::Length, true, true, true, false},
        {"hole_size", "Size of a drilled hole", V::Length, true, false, true, false},
        {"length", "Length of a net", V::LengthOrTime, true, true, true, false},
        {"net_chain_length", "Length of a chain of nets from its beginning to its end", V::LengthOrTime, true, true, true, false},
        {"stub_length", "Length of what branches off a chain of nets", V::LengthOrTime, true, false, true, false},
        {"return_path", "Copper that must lie under a chain of nets", V::Items, false, false, false, false},
        {"skew", "Difference in length to the longest of the nets that fit", V::LengthOrTime, true, true, true, false},
        {"diff_pair_gap", "Gap between the two tracks of a differential pair", V::Length, true, true, true, false},
        {"diff_pair_uncoupled", "How far the two tracks of a pair may run apart", V::Length, false, false, true, false},
        {"min_resolved_spokes", "Spokes that join a pad with thermal relief to the pour", V::Count, true, false, false, false},
        {"text_height", "Height of a text", V::Length, true, false, true, false},
        {"text_thickness", "Width of the strokes of a text", V::Length, true, false, true, false},
        {"disallow", "What must not be there", V::Items, false, false, false, false},
        {"assertion", "What must be true", V::Test, false, false, false, false},
        {"zone_connection", "How a pour joins the pads of its net", V::Connection, false, false, false, false},
        {"thermal_relief_gap", "Gap of the thermal relief", V::Length, true, false, false, false},
        {"thermal_spoke_width", "Width of the spokes of the thermal relief", V::Length, false, true, false, false},
        {"solder_mask_expansion", "Mask opening larger than the pad by", V::Length, false, true, false, false},
        {"solder_paste_abs_margin", "Paste opening larger than the pad by", V::Length, false, true, false, false},
        {"solder_paste_rel_margin", "Paste opening larger than the pad by, as a part of its size", V::Count, false, true, false, false},
        {"bridged_mask", "Mask openings may run into each other", V::Items, false, false, false, false},
        {"solder_mask_sliver", "Strip of solder mask left between two openings", V::Length, true, false, false, true},
        {"line_width", "Width of a drawn line", V::Length, true, false, true, false},
        {"hole_aspect_ratio", "Depth of a plated hole over its diameter", V::Count, false, false, true, false},
        {"microvia_stack_depth", "Micro vias stacked on each other", V::Count, false, false, true, false},
    };
    return types;
}

CustomRules::CustomRules(const std::string& text) {
    for (const List& list : listsOf(text)) {
        const auto fail = [&](const List& at, const std::string& why) { throw std::runtime_error("line " + std::to_string(at.line) + ": " + why); };
        if (list.head() == "version") continue;
        if (list.head() != "rule") fail(list, "'" + list.head() + "' is no rule");
        Rule rule;
        if (list.parts.size() < 2 || list.parts[1].isList) fail(list, "the rule has no name");
        rule.name = list.parts[1].word;
        for (std::size_t i = 2; i < list.parts.size(); ++i) {
            const List& part = list.parts[i];
            if (!part.isList) fail(part, "'" + part.word + "' is not expected in the rule " + rule.name);
            const std::string& head = part.head();
            const auto word = [&]() -> const std::string& {
                if (part.parts.size() < 2 || part.parts[1].isList) fail(part, "(" + head + ") of the rule " + rule.name + " says nothing");
                return part.parts[1].word;
            };
            if (head == "condition") {
                rule.condition = word();
                if (rule.condition.find_first_not_of(" \t\r\n") == std::string::npos) continue;
                try {
                    rule.test = std::make_shared<const RuleTest>(TestReader(rule.condition).read());
                } catch (const std::exception& error) {
                    fail(part, error.what());
                }
            } else if (head == "layer") {
                rule.layer = word();
            } else if (head == "severity") {
                const std::string& name = word();
                if (name != "error" && name != "warning" && name != "ignore" && name != "exclusion") fail(part, "a severity is error, warning, ignore or exclusion");
                rule.severity = name == "error" ? Severity::Error : name == "warning" ? Severity::Warning : Severity::Ignore;
            } else if (head == "constraint") {
                RuleConstraint constraint;
                constraint.type = word();
                if (constraint.type == "mechanical_clearance") constraint.type = "physical_clearance";
                if (constraint.type == "mechanical_hole_clearance") constraint.type = "physical_hole_clearance";
                if (constraint.type == "min_track_width") constraint.type = "track_width";
                if (constraint.type == "hole") constraint.type = "hole_size";   // as KiCad 5 called it
                const auto& types = constraintTypes();
                const auto known = std::find_if(types.begin(), types.end(), [&](const ConstraintType& type) { return constraint.type == type.type; });
                if (known == types.end()) fail(part, "there is no constraint " + constraint.type);
                for (std::size_t k = 2; k < part.parts.size(); ++k) {
                    const List& say = part.parts[k];
                    if (!say.isList) {
                        if (constraint.type == "assertion") constraint.test = say.word;
                        else constraint.items.push_back(say.word);
                        continue;
                    }
                    if (say.head() == "within_diff_pairs") {
                        constraint.items.push_back(say.head());
                        continue;
                    }
                    if (constraint.type == "return_path" && (say.head() == "layer" || say.head() == "net") && say.parts.size() == 2 && !say.parts[1].isList) {
                        constraint.items.push_back(say.head() + "=" + say.parts[1].word);
                        continue;
                    }
                    if (say.parts.size() < 2 || say.parts[1].isList) fail(say, "(" + say.head() + ") has no value");
                    std::string given = say.parts[1].word;
                    if (say.parts.size() > 2 && !say.parts[2].isList) given += say.parts[2].word;   // "0.2 mm"
                    double value = 0;
                    if (!measured(given, value, &constraint.time)) fail(say, "'" + given + "' is no value with a unit (mm, mil, in, um)");
                    if (say.head() == "min") constraint.min = value;
                    else if (say.head() == "opt") constraint.opt = value;
                    else if (say.head() == "max") constraint.max = value;
                    else fail(say, "a constraint has (min), (opt) and (max), not (" + say.head() + ")");
                }
                if (constraint.type == "disallow" && constraint.items.empty()) fail(part, "disallow names nothing: track, via, pad, zone, text, graphic, hole, footprint");
                if (constraint.type == "return_path" && std::none_of(constraint.items.begin(), constraint.items.end(), [](const std::string& one) { return one.rfind("layer=", 0) == 0; })) fail(part, "return_path names no (layer)");
                if (constraint.type == "assertion") {
                    try {
                        (void)TestReader(constraint.test).read();
                    } catch (const std::exception& error) {
                        fail(part, error.what());
                    }
                }
                rule.constraints.push_back(std::move(constraint));
            } else {
                fail(part, "(" + head + ") is not expected in the rule " + rule.name);
            }
        }
        for (RuleConstraint& constraint : rule.constraints) constraint.rule = rule.name, constraint.severity = rule.severity;
        m_rules.push_back(std::move(rule));
    }
}

bool CustomRules::has(const std::string& type) const {
    return std::any_of(m_rules.begin(), m_rules.end(), [&](const Rule& rule) {
        return std::any_of(rule.constraints.begin(), rule.constraints.end(), [&](const RuleConstraint& c) { return c.type == type; });
    });
}

double CustomRules::widest(const std::string& type) const {
    double most = 0;
    for (const Rule& rule : m_rules) {
        for (const RuleConstraint& c : rule.constraints) {
            if (c.type == type && c.min) most = std::max(most, *c.min);
        }
    }
    return most;
}

std::vector<const RuleConstraint*> CustomRules::all(const Board& board, const std::string& type, const RuleItem& a, const RuleItem* b, int layer) const {
    std::vector<const RuleConstraint*> found;
    for (auto rule = m_rules.rbegin(); rule != m_rules.rend(); ++rule) {
        const RuleConstraint* holds = nullptr;
        for (const RuleConstraint& c : rule->constraints) {
            if (c.type == type) holds = &c;
        }
        if (!holds || !onLayer(board, rule->layer, layer, a)) continue;
        if (rule->test) {
            const int on = layer >= 0 ? layer : a.layer;
            if (!worked({board, &a, b, on}, *rule->test).truth() && !(b && worked({board, b, &a, on}, *rule->test).truth())) continue;
        }
        found.push_back(holds);
    }
    return found;
}

const RuleConstraint* CustomRules::find(const Board& board, const std::string& type, const RuleItem& a, const RuleItem* b, int layer) const {
    const std::vector<const RuleConstraint*> found = m_rules.empty() ? std::vector<const RuleConstraint*>{} : all(board, type, a, b, layer);
    return found.empty() ? nullptr : found.front();
}

bool CustomRules::holds(const Board& board, const std::string& test, const RuleItem& a) { return worked({board, &a, nullptr, a.layer}, TestReader(test).read()).truth(); }

std::set<std::string> partClassesOf(const Board& board, int index) {
    const Footprint& footprint = board.footprints[static_cast<std::size_t>(index)];
    std::set<std::string> classes = footprint.partClasses;
    if (board.rules.partClasses.empty() && !board.rules.sheetsAreClasses) return classes;
    thread_local int depth = 0;   // a condition that asks for a class itself
    if (depth > 0) return classes;
    struct Deeper { Deeper() { ++depth; } ~Deeper() { --depth; } } deeper;
    RuleItem item;
    item.kind = RuleItem::Kind::Footprint, item.index = index, item.layer = footprint.side == Side::Back ? board.copperLayers - 1 : 0;
    item.shape = Shape::circle(toVec(footprint.position), 0);
    const auto trimmed = [](const std::string& text) {
        const std::size_t from = text.find_first_not_of(" \t"), to = text.find_last_not_of(" \t");
        return from == std::string::npos ? std::string() : text.substr(from, to - from + 1);
    };
    std::optional<std::string> sheet;
    const auto sheetName = [&]() -> const std::string& {
        if (!sheet) sheet.emplace(), sheetsOf(board.schematic, "", footprint.reference, *sheet);
        return *sheet;
    };
    for (const PartClass& one : board.rules.partClasses) {
        if (one.name.empty() || classes.count(one.name)) continue;
        if (!one.references.empty()) {
            bool named = false;
            for (std::size_t from = 0; from <= one.references.size() && !named;) {
                const std::size_t to = std::min(one.references.find(',', from), one.references.size());
                named = matchesPattern(footprint.reference, trimmed(one.references.substr(from, to - from)));
                from = to + 1;
            }
            if (!named) continue;
        }
        if (!one.footprint.empty() && !matchesPattern(footprint.name, one.footprint)) continue;
        if (!one.side.empty() && (one.side == "back") != (footprint.side == Side::Back)) continue;
        if (!one.rotation.empty() && std::abs(std::remainder(footprint.rotation - std::strtod(one.rotation.c_str(), nullptr), 360.0)) > 1e-6) continue;
        if (!one.sheet.empty() && !matchesPattern(sheetName(), one.sheet)) continue;
        if (!one.field.empty()) {
            const std::size_t is = one.field.find('=');
            const Value held = property(board, item, trimmed(one.field.substr(0, is)));
            if (!held.known || !matchesPattern(held.isText ? held.text : std::string(), is == std::string::npos ? "*" : trimmed(one.field.substr(is + 1)))) continue;
        }
        if (!one.condition.empty()) {
            try {
                if (!CustomRules::holds(board, one.condition, item)) continue;
            } catch (const std::exception&) {
                continue;   // partClassProblem() says so
            }
        }
        classes.insert(one.name);
    }
    if (board.rules.sheetsAreClasses && !sheetName().empty()) classes.insert(sheetName());
    return classes;
}

std::string partClassProblem(const PartClass& partClass) {
    if (partClass.name.empty()) return "a class of parts has no name";
    if (partClass.condition.empty()) return {};
    try {
        TestReader(partClass.condition).read();
    } catch (const std::exception& wrong) {
        return partClass.name + ": " + wrong.what();
    }
    return {};
}

namespace {

// "A.NetClass == 'HV' && B.NetName == 'GND'" as two sides; false when the condition says anything else.
bool netSides(const RuleTest& test, std::string& a, std::string& b) {
    if (test.op == RuleTest::Op::And) return netSides(test.parts[0], a, b) && netSides(test.parts[1], a, b);
    std::string name, text;
    char item = 'A';
    if (test.op == RuleTest::Op::Equal && test.parts[0].op == RuleTest::Op::Property && test.parts[1].op == RuleTest::Op::Constant && test.parts[1].value.isText) {
        name = lower(test.parts[0].name), item = test.parts[0].item, text = test.parts[1].value.text;
    } else if (test.op == RuleTest::Op::Call && lower(test.name) == "hasnetclass" && test.parts.size() == 1 && test.parts[0].value.isText) {
        name = "netclass", item = test.item, text = test.parts[0].value.text;
    } else {
        return false;
    }
    if (item == 'L') return false;
    std::string& side = item == 'B' ? b : a;
    if (!side.empty()) return false;
    if (name == "netclass" || name == "net_class") side = "@" + text;
    else if (name == "netname" || name == "net_name") side = text;
    else return false;
    return true;
}

}  // namespace

std::vector<PairClearance> CustomRules::netClearances() const {
    std::vector<PairClearance> pairs;
    for (auto rule = m_rules.rbegin(); rule != m_rules.rend(); ++rule) {
        for (const RuleConstraint& c : rule->constraints) {
            if (c.type != "clearance" || !c.min || *c.min <= 0) continue;
            std::string a, b;
            if (rule->test && !netSides(*rule->test, a, b)) continue;
            pairs.push_back({a.empty() ? "*" : a, b.empty() ? "*" : b, toCoord(*c.min), rule->layer});
        }
    }
    return pairs;
}

void setCustomRules(Rules& rules, const std::string& text) {
    const CustomRules read(text);
    rules.customRules = text.find_first_not_of(" \t\r\n") == std::string::npos ? std::string() : text;
    rules.ruledClearances = read.netClearances();
}

const CustomRules& customRulesOf(const Board& board) {
    thread_local std::string text;
    thread_local CustomRules read;
    if (text != board.rules.customRules) {
        text = board.rules.customRules;
        try {
            read = CustomRules(text);
        } catch (const std::exception&) {
            read = CustomRules();
        }
    }
    return read;
}

RuleItem ruleItem(const CopperItem& item) {
    RuleItem asked;
    switch (item.kind) {
        case CopperItem::Kind::Pad: asked.kind = RuleItem::Kind::Pad; asked.padIndex = item.padIndex; break;
        case CopperItem::Kind::Track: asked.kind = RuleItem::Kind::Track; break;
        case CopperItem::Kind::Via: asked.kind = RuleItem::Kind::Via; break;
        case CopperItem::Kind::Zone: asked.kind = RuleItem::Kind::Zone; break;
    }
    asked.index = item.index;
    asked.net = item.net;
    asked.layer = item.layer;
    asked.shape = item.shape;
    return asked;
}

RuleItem padItem(const Board& board, const Footprint& footprint, const Pad& pad) {
    RuleItem item;
    item.kind = RuleItem::Kind::Pad;
    const auto at = std::find_if(board.footprints.begin(), board.footprints.end(), [&](const Footprint& f) { return &f == &footprint; });
    if (at == board.footprints.end()) return {};
    item.index = static_cast<int>(at - board.footprints.begin());
    item.padIndex = static_cast<int>(&pad - footprint.pads.data());
    item.net = pad.net;
    item.layer = pad.type == PadType::Smd ? ((footprint.side == Side::Back) != pad.opposite ? board.copperLayers - 1 : 0) : -1;
    item.shape = padShape(footprint, pad);
    return item;
}

Coord Board::maskExpansionOf(const Footprint& footprint, const Pad& pad) const {
    if (!rules.customRules.empty() && customRulesOf(*this).has("solder_mask_expansion")) {
        const RuleItem item = padItem(*this, footprint, pad);
        const RuleConstraint* rule = item.kind == RuleItem::Kind::Pad ? customRulesOf(*this).find(*this, "solder_mask_expansion", item) : nullptr;
        if (rule && rule->opt) return toCoord(*rule->opt);
    }
    return pad.maskExpansion ? *pad.maskExpansion : footprint.maskExpansion ? *footprint.maskExpansion : rules.maskExpansion;
}

Coord Board::pasteShrinkOf(const Footprint& footprint, const Pad& pad) const {
    if (!rules.customRules.empty()) {
        const CustomRules& custom = customRulesOf(*this);
        if (custom.has("solder_paste_abs_margin") || custom.has("solder_paste_rel_margin")) {
            const RuleItem item = padItem(*this, footprint, pad);
            const bool known = item.kind == RuleItem::Kind::Pad;
            const RuleConstraint* fixed = known ? custom.find(*this, "solder_paste_abs_margin", item) : nullptr;
            const RuleConstraint* part = known ? custom.find(*this, "solder_paste_rel_margin", item) : nullptr;
            if ((fixed && fixed->opt) || (part && part->opt)) {
                return toCoord(-(fixed && fixed->opt ? *fixed->opt : 0) - (part && part->opt ? *part->opt * static_cast<double>(std::min(pad.width, pad.height)) : 0));
            }
        }
    }
    return pad.pasteShrink ? *pad.pasteShrink : footprint.pasteShrink ? *footprint.pasteShrink : rules.pasteShrink;
}

std::string readableRules(const std::string& text, std::vector<std::string>* left) {
    std::string out;
    std::size_t start = std::string::npos, done = 0;
    int depth = 0, line = 1, firstLine = 1;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') ++line;
        if (c == '#') {
            while (i + 1 < text.size() && text[i + 1] != '\n') ++i;
        } else if (c == '"') {
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\') ++i;
                else if (text[i] == '\n') ++line;
            }
        } else if (c == '(') {
            if (depth++ == 0) start = i, firstLine = line;
        } else if (c == ')' && depth > 0 && --depth == 0) {
            const std::string one = text.substr(start, i + 1 - start);
            out += text.substr(done, start - done);
            done = i + 1;
            try {
                (void)CustomRules(one);
                out += one;
            } catch (const std::exception& error) {
                // Kept as a remark: nothing of the file is lost, and what is wrong can be put right.
                std::string why = error.what();
                if (why.rfind("line ", 0) == 0) {
                    const std::size_t colon = why.find(':');
                    if (colon != std::string::npos) why = "line " + std::to_string(firstLine + std::atoi(why.c_str() + 5) - 1) + why.substr(colon);
                }
                if (left) left->push_back(why);
                out += "# ";
                for (char letter : one) {
                    out += letter;
                    if (letter == '\n') out += "# ";
                }
                if (done < text.size() && text[done] != '\n') out += '\n';
            }
        }
    }
    if (depth > 0 && start != std::string::npos && left) left->push_back("line " + std::to_string(firstLine) + ": a ) is missing");
    return out + (depth > 0 ? std::string() : text.substr(done));
}

std::string customRuleText(const CustomRules::Rule& rule) {
    const auto quoted = [](const std::string& text) {
        std::string out = "\"";
        for (char c : text) {
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + "\"";
    };
    std::string out = "(rule " + quoted(rule.name) + "\n";
    if (rule.severity) out += std::string("  (severity ") + severityName(*rule.severity) + ")\n";
    if (!rule.layer.empty()) out += "  (layer " + quoted(rule.layer) + ")\n";
    if (!rule.condition.empty()) out += "  (condition " + quoted(rule.condition) + ")\n";
    for (std::size_t i = 0; i < rule.constraints.size(); ++i) {
        const RuleConstraint& c = rule.constraints[i];
        const auto& types = constraintTypes();
        const auto known = std::find_if(types.begin(), types.end(), [&](const ConstraintType& type) { return c.type == type.type; });
        const bool plain = known != types.end() && (known->value == ConstraintType::Value::Count || known->value == ConstraintType::Value::Angle);
        const auto value = [&](double v) {
            char buffer[48];
            std::snprintf(buffer, sizeof buffer, "%.6f", plain || c.time ? v : v / 1e6);
            std::string number = buffer;
            std::replace(number.begin(), number.end(), ',', '.');
            while (number.find('.') != std::string::npos && (number.back() == '0' || number.back() == '.')) {
                const bool dot = number.back() == '.';
                number.pop_back();
                if (dot) break;
            }
            return number + (c.time ? "ps" : plain ? "" : "mm");
        };
        out += "  (constraint " + c.type;
        for (const std::string& item : c.items) {
            const std::size_t is = c.type == "return_path" ? item.find('=') : std::string::npos;
            out += is == std::string::npos ? " " + item : " (" + item.substr(0, is) + " " + quoted(item.substr(is + 1)) + ")";
        }
        if (!c.test.empty()) out += " " + quoted(c.test);
        if (c.min) out += " (min " + value(*c.min) + ")";
        if (c.opt) out += " (opt " + value(*c.opt) + ")";
        if (c.max) out += " (max " + value(*c.max) + ")";
        out += ")\n";
    }
    return out + ")\n";
}

}  // namespace ctrleda::core
