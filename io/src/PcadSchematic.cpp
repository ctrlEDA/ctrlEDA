// Schematics of P-CAD saved as ASCII.

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

#include "PcadFile.h"
#include "TextBoard.h"
#include "TextSheet.h"
#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/TextSchematics.h"

namespace ctrleda::io {

using namespace core;
using namespace pcad;

namespace {

PinType pinTypeOf(const std::string& type) {
    static const std::map<std::string, PinType> types{{"passive", PinType::Passive}, {"pasive", PinType::Passive}, {"input", PinType::Input}, {"output", PinType::Output},
        {"bidirectional", PinType::Bidirectional}, {"power", PinType::PowerIn}, {"threestate", PinType::TriState}, {"openl", PinType::OpenCollector}, {"openh", PinType::OpenCollector}};
    const auto found = types.find(lower(type));
    return found == types.end() ? PinType::Unspecified : found->second;
}

std::string trimmed(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t"), last = text.find_last_not_of(" \t");
    return first == std::string::npos ? std::string() : text.substr(first, last + 1 - first);
}

class Reader : PcadUnits {
public:
    Reader(const std::string& text, KicadProjectReport* report) : m_top(parsePcad(text)), m_report(report) {
        readUnit(m_top);
        for (const Node& one : m_top.inside) {
            if (one.name == "library") {
                for (const Node& def : one.inside) {
                    if (def.name == "symboldef") m_symbols[lower(def.word())] = &def;
                    else if (def.name == "compdef") m_components[lower(def.word())] = &def;
                    else if (def.name == "textstyledef") m_styles[lower(def.word())] = &def;
                    else if (def.name == "compalias") {
                        // "ALIAS NAME" in one text, or in two.
                        std::string alias = def.word(0), of = def.word(1);
                        if (const std::size_t gap = alias.find(' '); of.empty() && gap != std::string::npos) of = alias.substr(gap + 1), alias = alias.substr(0, gap);
                        m_aliases[lower(alias)] = lower(of);
                    }
                }
            } else if (one.name == "netlist") {
                for (const Node& item : one.inside) {
                    if (item.name == "compinst") m_parts[item.word()] = &item;
                    else if (item.name == "net") {
                        for (const Node& pin : item.inside) {
                            if (pin.name != "node") continue;
                            std::string part = pin.word(0), number = pin.word(1);
                            if (const std::size_t gap = part.find(' '); number.empty() && gap != std::string::npos) number = part.substr(gap + 1), part = part.substr(0, gap);
                            m_netOf[{part, number}] = item.word();
                            m_nets[item.word()].push_back({part, number});
                        }
                    }
                }
            } else if (one.name == "schematicdesign") m_design = &one;
        }
        if (!m_design) throw std::runtime_error("The file of P-CAD cannot be read: the file is damaged");
    }

    Schematic read() {
        std::vector<NamedPage> pages;
        for (const Node& one : m_design->inside) {
            if (one.name != "sheet") continue;
            pages.push_back({});
            page(one, pages.back());
        }
        if (pages.empty()) throw std::runtime_error("The schematic has no sheets");
        // Pins that are drawn nowhere, joined by the netlist alone (the supply of a logic gate): under the first unit.
        std::map<std::string, std::set<std::string>> drawn;
        std::map<std::string, std::pair<std::size_t, std::size_t>> first;
        for (std::size_t p = 0; p < pages.size(); ++p) {
            for (std::size_t i = 0; i < pages[p].sheet.symbols.size(); ++i) {
                const SchSymbol& part = pages[p].sheet.symbols[i];
                if (part.symbol.power) continue;
                first.emplace(part.reference, std::pair{p, i});
                for (const SymbolPin& pin : part.symbol.pins) drawn[part.reference].insert(pin.number);
            }
        }
        std::map<std::string, int> added;
        for (const auto& [pin, net] : m_netOf) {
            const auto part = first.find(pin.first);
            if (part == first.end() || drawn[pin.first].count(pin.second)) continue;
            Schematic& sheet = pages[part->second.first].sheet;
            SchSymbol& symbol = sheet.symbols[part->second.second];
            Coord left = 0, low = 0;
            for (const SymbolPin& one : symbol.symbol.pins) if (!added.count(pin.first) || one.type != PinType::PowerIn) left = std::min(left, one.at.x), low = std::min(low, one.at.y);
            for (const SymbolGraphic& one : symbol.symbol.graphics) for (Point p : graphicCorners(one)) left = std::min(left, p.x), low = std::min(low, p.y);
            SymbolPin made;
            made.number = pin.second, made.name = pinName(pin.first, pin.second), made.type = PinType::PowerIn, made.angle = 90;
            made.at = {(left / kSchematicGrid + 2 * added[pin.first]++) * kSchematicGrid, (low / kSchematicGrid - 3) * kSchematicGrid};
            symbol.symbol.pins.push_back(made);
            sheet.labels.push_back({net, pinPosition(symbol, made), true});
        }
        nameNets(pages, [](const std::string& net) { return net.rfind("NET", 0) == 0 && net.size() > 3 && net.find_first_not_of("0123456789", 3) == std::string::npos; });
        std::vector<std::pair<std::string, Schematic>> all;
        for (NamedPage& one : pages) all.push_back({one.name, std::move(one.sheet)});
        Schematic made = pagesTogether(std::move(all));
        finishSchematic(made, m_report);
        compareNets(made, partNets(), [&](const std::string& words) { note(words); });
        return made;
    }

private:
    Node m_top;
    KicadProjectReport* m_report;
    std::set<std::string> m_said;
    const Node* m_design = nullptr;
    std::map<std::string, const Node*> m_symbols, m_components, m_styles, m_parts;
    std::map<std::string, std::string> m_aliases;
    std::map<std::pair<std::string, std::string>, std::string> m_netOf;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_nets;
    int m_supplies = 0;

    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }
    const Node* component(const std::string& name) const {
        std::string key = lower(name);
        if (const auto alias = m_aliases.find(key); alias != m_aliases.end() && !m_components.count(key)) key = alias->second;
        const auto found = m_components.find(key);
        return found == m_components.end() ? nullptr : found->second;
    }
    const Node* componentOf(const std::string& reference) const {
        const auto part = m_parts.find(reference);
        if (part == m_parts.end()) return nullptr;
        const Node* found = component(part->second->of("compref"));
        return found ? found : component(part->second->of("originalname"));
    }
    std::string pinName(const std::string& reference, const std::string& number) const {
        if (const Node* def = componentOf(reference)) for (const Node& pin : def->inside) if (pin.name == "comppin" && pin.word() == number) return pin.of("pinname");
        return {};
    }
    static bool supply(const Node* def) {
        const Node* head = def ? def->child("compheader") : nullptr;
        return head && lower(head->of("comptype")) == "power";
    }
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> partNets() const {
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> made;
        for (const auto& [net, pins] : m_nets) for (const auto& pin : pins) if (!supply(componentOf(pin.first))) made[net].push_back(pin);
        return made;
    }

    std::vector<Point> points(const Node& in) const {
        std::vector<Point> made;
        for (const Node* pt : pointsOf(in)) made.push_back(point(*pt));
        return made;
    }
    static SymbolGraphic::Stroke strokeOf(const Node& one) {
        const std::string style = lower(one.of("style"));
        return style.rfind("dash", 0) == 0 ? SymbolGraphic::Stroke::Dashed : style.rfind("dot", 0) == 0 ? SymbolGraphic::Stroke::Dotted : SymbolGraphic::Stroke::Solid;
    }
    // The height of a capital letter times 4/3, as texts are measured here.
    Coord sizeOf(const Node& text) const {
        const auto style = m_styles.find(lower(text.of("textstyleref")));
        const Node* font = style == m_styles.end() ? nullptr : style->second->child("font");
        const Coord height = font ? length(*font, "fontheight", 2'540'000) : 2'540'000;
        return std::clamp<Coord>(static_cast<Coord>(static_cast<double>(height) * 0.7 * 4 / 3), 300'000, 100'000'000);
    }
    SchText noteFrom(const Node& one, const std::string& words) const {
        const std::string where = lower(one.of("justify"));
        const auto has = [&](const char* side) { return where.find(side) != std::string::npos; };
        const Node* pt = one.child("pt");
        SchText made = noteOf(words, pt ? point(*pt) : Point{}, sizeOf(one), static_cast<int>(std::lround(angle(one))), has("right") ? 1 : has("left") || where.empty() ? -1 : 0, has("upper") ? 1 : has("lower") || where.empty() ? -1 : 0);
        if (const auto style = m_styles.find(lower(one.of("textstyleref"))); style != m_styles.end()) {
            for (const Node& font : style->second->inside) if (font.name == "font" && lower(font.of("fonttype")) == "truetype" && lower(style->second->of("textstyledisplayttype")) != "false") made.bold = std::atoi(font.of("fontweight").c_str()) >= 600, made.italic = lower(font.of("fontitalic")) == "true";
        }
        return made;
    }
    std::vector<SymbolGraphic> drawing(const Node& one) const {
        std::vector<SymbolGraphic> made;
        const std::vector<Point> pts = points(one);
        if (one.name == "line") {
            for (std::size_t i = 1; i < pts.size(); ++i) if (pts[i - 1] != pts[i]) made.push_back(lineOf(pts[i - 1], pts[i]));
        } else if (one.name == "arc" && !pts.empty()) {
            made.push_back(arcOf(pts[0], static_cast<double>(length(one, "radius")), angle(one, "startangle"), angle(one, "sweepangle")));
        } else if (one.name == "triplepointarc" && pts.size() >= 3) {
            const auto turned = [&](Point p) { return std::atan2(static_cast<double>(p.y - pts[0].y), static_cast<double>(p.x - pts[0].x)) * 180 / 3.14159265358979323846; };
            double sweep = pts[1] == pts[2] ? 360 : turned(pts[2]) - turned(pts[1]);
            while (sweep <= 0) sweep += 360;
            made.push_back(arcOf(pts[0], std::hypot(static_cast<double>(pts[1].x - pts[0].x), static_cast<double>(pts[1].y - pts[0].y)), turned(pts[1]), sweep));
        } else if (one.name == "poly" && pts.size() >= 3) {
            made.push_back(shapeOf(pts, true));
        }
        for (SymbolGraphic& graphic : made) graphic.stroke = strokeOf(one);
        return made;
    }

    SymbolDef symbolOf(const Node& def, const Node* component, int unit) const {
        SymbolDef made;
        made.name = component ? component->word() : def.word();
        if (const std::string original = (component ? component : &def)->of("originalname"); !original.empty()) made.name = original;
        bool names = false, numbers = false;
        for (const Node& one : def.inside) {
            if (one.name == "pin") {
                SymbolPin pin;
                const int number = std::atoi(one.of("pinnum").c_str()), way = ((static_cast<int>(std::lround(angle(one) / 90)) * 90) % 360 + 360) % 360;
                pin.length = length(one, "pinlength");
                if (const Node* pt = one.child("pt")) pin.at = point(*pt);   // where it leaves the body
                (way % 180 == 0 ? pin.at.x : pin.at.y) += way < 180 ? pin.length : -pin.length;
                pin.angle = (way + 180) % 360;
                pin.number = one.of("defaultpindes");
                const Node* named = one.child("pinname");
                if (named && named->child("text")) pin.name = named->child("text")->word();
                if (component) {
                    for (const Node& known : component->inside) {
                        if (known.name != "comppin" || std::atoi(known.of("sympinnum").c_str()) != number || std::max(1, std::atoi(known.of("partnum").c_str())) != unit) continue;
                        pin.number = known.word();
                        if (const std::string own = known.of("pinname"); !own.empty()) pin.name = own;
                        pin.type = pinTypeOf(known.of("pintype"));
                        break;
                    }
                }
                if (pin.number.empty()) pin.number = std::to_string(number);
                if (const Node* shown = one.child("pindisplay")) names = names || lower(shown->of("disppinname")) == "true", numbers = numbers || lower(shown->of("disppindes")) == "true";
                if (lower(one.of("outsideedgestyle")) == "dot" && pin.length > 0) {   // the ring of an inverted pin
                    const Coord r = std::min<Coord>(pin.length / 4, 635'000);
                    Point centre = pin.at;
                    (way % 180 == 0 ? centre.x : centre.y) += (way < 180 ? -1 : 1) * (pin.length - r);
                    made.graphics.push_back(circleOf(centre, r));
                }
                made.pins.push_back(pin);
            } else if (one.name == "text") {
                const SchText words = noteFrom(one, one.word());
                const auto [low, high] = noteRoom(words);
                SymbolGraphic text;
                text.kind = SymbolGraphic::Kind::Text, text.text = one.word(), text.radius = words.size * 3 / 4, text.a = {(low.x + high.x) / 2, (low.y + high.y) / 2};
                if (!text.text.empty()) made.graphics.push_back(text);
            } else {
                for (const SymbolGraphic& graphic : drawing(one)) made.graphics.push_back(graphic);
            }
        }
        made.hidePinNames = !names, made.hidePinNumbers = !numbers && names;
        if (component) {
            if (const Node* head = component->child("compheader")) {
                made.units = std::max(1, std::atoi(head->of("numparts").c_str()));
                made.prefix = head->of("refdesprefix").empty() ? "U" : head->of("refdesprefix");
            }
            if (const Node* pattern = component->child("attachedpattern")) made.footprint = pattern->of("patternname");
        }
        return made;
    }

    void part(const Node& one, NamedPage& page) {
        const std::string reference = one.of("refdesref");
        const Node* def = componentOf(reference);
        const auto symbol = m_symbols.find(lower(one.of("symbolref")));
        if (symbol == m_symbols.end()) { note("Parts whose symbol is not in the file were left out."); return; }
        const int unit = std::max(1, std::atoi(one.of("partnum").c_str()));
        SchSymbol placed;
        placed.symbol = symbolOf(*symbol->second, def, unit);
        placed.unit = unit, placed.reference = reference;
        const auto instance = m_parts.find(reference);
        placed.value = instance == m_parts.end() ? "" : instance->second->of("compvalue");
        if (placed.value.empty()) placed.value = placed.symbol.name;
        placed.footprint = placed.symbol.footprint;
        if (instance != m_parts.end()) if (const std::string own = instance->second->of("patternname"); !own.empty()) placed.footprint = own;
        for (const Node* from : {def, instance == m_parts.end() ? nullptr : instance->second}) {
            if (!from) continue;
            for (const Node& attr : from->inside) {
                if (attr.name != "attr") continue;
                std::string key = attr.word(0), value = attr.word(1);
                if (const std::size_t gap = key.find(' '); value.empty() && gap != std::string::npos) value = key.substr(gap + 1), key = key.substr(0, gap);
                key = lower(trimmed(key)), value = trimmed(value);
                if (key.empty() || value.empty() || key == "refdes" || key == "type" || key == "value") continue;
                placed.fields[key == "partnumber" || key == "part number" ? "mpn" : key] = value;
            }
        }
        if (const Node* pt = one.child("pt")) placed.position = point(*pt);
        const int turn = ((static_cast<int>(std::lround(angle(one) / 90)) * 90) % 360 + 360) % 360;
        placed.rotation = turn, placed.mirror = lower(one.of("isflipped")) == "true";
        if (placed.mirror && turn % 180 == 90) {
            // Turned first or mirrored first: the way whose pins are on more wires of their nets is right.
            const auto fits = [&](int rotation) {
                placed.rotation = rotation;
                int hits = 0;
                for (const SymbolPin& pin : placed.symbol.pins) {
                    const auto net = m_netOf.find({reference, pin.number});
                    const Point at = pinPosition(placed, pin);
                    for (std::size_t i = 0; i < page.sheet.wires.size(); ++i) hits += net != m_netOf.end() && page.nets[i] == net->second && onRun(at, page.sheet.wires[i].a, page.sheet.wires[i].b) ? 1 : 0;
                }
                return hits;
            };
            const int after = fits(360 - turn), before = fits(turn);
            placed.rotation = before > after ? turn : 360 - turn;
        }
        if (supply(def)) {
            const auto net = placed.symbol.pins.empty() ? m_netOf.end() : m_netOf.find({reference, placed.symbol.pins[0].number});
            placed.value = net != m_netOf.end() ? net->second : placed.symbol.pins.empty() ? placed.value : placed.symbol.pins[0].name;
            placed.symbol.power = true, placed.symbol.units = 1, placed.unit = 1, placed.hideReference = true;
            placed.reference = "#PWR" + std::to_string(++m_supplies), placed.footprint.clear(), placed.fields.clear();
            for (SymbolPin& pin : placed.symbol.pins) pin.type = PinType::PowerIn;
            for (const SymbolPin& pin : placed.symbol.pins) page.known.push_back({pinPosition(placed, pin), placed.value});
            page.sheet.symbols.push_back(placed);
            return;
        }
        const SymbolTexts usual = symbolTexts(placed);
        for (const Node& attr : one.inside) {
            if (attr.name != "attr") continue;
            const std::string key = lower(trimmed(attr.word()));
            const bool hidden = lower(attr.of("isvisible")) == "false";
            const std::string where = lower(attr.of("justify"));
            const int align = where.find("right") != std::string::npos ? 1 : where.empty() || where.find("left") != std::string::npos ? -1 : 0;
            const Node* pt = attr.child("pt");
            const Point at = pt ? point(*pt) : Point{};
            if (key == "refdes") {
                placed.hideReference = hidden;
                if (pt && usual.hasReference && (at.x != 0 || at.y != 0)) placed.referenceShift = shiftOfText(at, align, referenceText(placed), usual.reference, usual.centred);
            } else if (key == "value" || key == "type") {
                placed.hideValue = hidden;
                if (pt && (at.x != 0 || at.y != 0)) placed.valueShift = shiftOfText(at, align, placed.value, usual.value, usual.centred);
            }
        }
        page.sheet.symbols.push_back(placed);
    }

    void page(const Node& all, NamedPage& page) {
        page.name = all.word();
        Schematic& sheet = page.sheet;
        title(sheet.sheet);
        std::map<std::string, std::vector<std::pair<Point, Point>>> buses;
        for (const Node& one : all.inside) {
            if (one.name == "wire") {
                if (const Node* line = one.child("line")) {
                    const std::vector<Point> pts = points(*line);
                    const std::string net = line->of("netnameref");
                    for (std::size_t i = 1; i < pts.size(); ++i) page.wire(pts[i - 1], pts[i], net);
                    if (lower(one.of("dispname")) == "true" && !net.empty() && pts.size() > 1) sheet.labels.push_back({net, pts[0]});
                }
            } else if (one.name == "bus") {
                const std::vector<Point> pts = points(one);
                for (std::size_t i = 1; i < pts.size(); ++i) page.wire(pts[i - 1], pts[i], "", true), buses[one.word()].push_back({pts[i - 1], pts[i]});
                if (lower(one.of("dispname")) == "true" && !pts.empty()) sheet.texts.push_back(noteOf(one.word(), pts[0], 1'800'000, 0, -1, -1));
            }
        }
        for (const Node& one : all.inside) if (one.name == "junction") if (const Node* pt = one.child("pt")) page.dot(point(*pt));
        for (const Node& one : all.inside) {
            const Node* pt = one.child("pt");
            if (one.name == "symbol") part(one, page);
            else if (one.name == "port" && pt) {
                const std::string net = one.of("netnameref"), type = lower(one.of("porttype"));
                if (net.empty()) continue;
                const bool both = type.find("_dbl_") != std::string::npos || type.rfind("both", 0) == 0;
                sheet.labels.push_back({net, point(*pt), true, false, type.rfind("nooutline", 0) == 0 || type.rfind("noangle", 0) == 0 ? LabelShape::Passive : both ? LabelShape::Bidirectional : type.rfind("left", 0) == 0 ? LabelShape::Input : LabelShape::Output});
            } else if (one.name == "busentry" && pt) {
                // From the end of the wire slanting to the bus.
                const Point from = point(*pt);
                const std::string way = lower(one.of("orient"));
                constexpr Coord step = kSchematicGrid;
                Point to{};
                bool found = false;
                for (const int side : {1, -1}) {
                    const Point end = way == "left" ? Point{from.x - step, from.y + side * step} : way == "right" ? Point{from.x + step, from.y + side * step} : way == "up" ? Point{from.x + side * step, from.y + step} : Point{from.x + side * step, from.y - step};
                    const std::vector<std::pair<Point, Point>>& runs = buses[one.of("busnameref")];
                    if (!found && std::any_of(runs.begin(), runs.end(), [&](const auto& run) { return onRun(end, run.first, run.second); })) to = end, found = true;
                }
                if (found) page.wire(from, to, "");
            } else if (one.name == "text") {
                if (!one.word().empty()) sheet.texts.push_back(noteFrom(one, one.word()));
            } else if (one.name == "field") {
                note("Fields of the frame drawn on the sheets were left out: the frame of ctrlEDA has them.");
            } else if (one.name == "ieeesymbol") {
                note("IEEE signs drawn on the sheets and in symbols were left out.");
            } else {
                for (const SymbolGraphic& graphic : drawing(one)) sheet.drawings.push_back(graphic);
            }
        }
        // Pins that only touch the pin of another part, or a net the file gives them without a wire.
        for (const SchSymbol& symbol : std::vector<SchSymbol>(sheet.symbols)) {
            if (symbol.symbol.power) continue;
            for (const SymbolPin& pin : symbol.symbol.pins) {
                const auto net = m_netOf.find({symbol.reference, pin.number});
                if (net == m_netOf.end() || m_nets[net->second].size() < 2) continue;
                const Point at = pinPosition(symbol, pin);
                const bool wired = std::any_of(sheet.wires.begin(), sheet.wires.end(), [&](const SchWire& wire) { return !wire.bus && onRun(at, wire.a, wire.b); }) ||
                                   std::any_of(sheet.labels.begin(), sheet.labels.end(), [&](const SchLabel& label) { return label.at == at; });
                const bool touched = std::any_of(sheet.symbols.begin(), sheet.symbols.end(), [&](const SchSymbol& other) {
                    return &other != &symbol && (other.reference != symbol.reference || other.unit != symbol.unit) && std::any_of(other.symbol.pins.begin(), other.symbol.pins.end(), [&](const SymbolPin& theirs) { return pinPosition(other, theirs) == at; });
                });
                if (!wired && !touched) sheet.labels.push_back({net->second, at, true});
            }
        }
    }

    void title(SheetInfo& sheet) const {
        const Node* head = m_design->child("schdesignheader");
        const Node* info = head ? head->child("designinfo") : nullptr;
        const Node* fields = info ? info->child("fieldset") : nullptr;
        if (!fields) return;
        for (const Node& field : fields->inside) {
            if (field.name != "fielddef" || field.word(1).empty()) continue;
            const std::string key = lower(field.word(0)), value = field.word(1);
            if (key == "title") sheet.title = value;
            else if (key == "drawing number") sheet.number = value;
            else if (key == "revision") sheet.revision = value;
            else if (key == "date") sheet.date = value;
            else if (key == "author") sheet.author = value;
            else if (key == "company name") sheet.company = value;
        }
    }
};

}  // namespace

bool isPcadSchematic(const std::string& text) {
    if (text.substr(0, 200).find("ACCEL_ASCII") == std::string::npos) return false;
    const std::string all = lowerCase(text);
    return all.find("(schematicdesign") != std::string::npos;
}

Schematic importPcadSchematic(const std::string& text, KicadProjectReport* report) {
    if (!isPcadSchematic(text)) throw std::runtime_error("This is no schematic of P-CAD saved as ASCII");
    return Reader(asUtf8(text), report).read();
}

}  // namespace ctrleda::io
