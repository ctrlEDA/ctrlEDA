// A small board and a small schematic of Easy-PC, written by hand after what each class keeps, in the form of an old
// version (2200) and of one DesignSpark PCB uses (20000), and the project that names them.
//
// Board, 40 x 30 mm: R1 on the front, J1 on the back, both on GND and SIG; a route with a via, in the newer one also a
// poured area and an opening. Schematic: the two parts, a sign for GND, a wire that leads nowhere on the third pin of J1.
#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "compound_file.h"

namespace easypc_sample {

struct Node;
class Out {
public:
    explicit Out(int version) : v(version) {}
    const int v;
    std::string d;

    Out& byte(unsigned x) { d += static_cast<char>(x); return *this; }
    Out& u16(unsigned x) { return byte(x & 0xFF).byte(x >> 8 & 0xFF); }
    Out& i32(int x) { return u16(static_cast<unsigned>(x) & 0xFFFF).u16(static_cast<unsigned>(x) >> 16); }
    Out& zeros(std::size_t n) { d.append(n, '\0'); return *this; }
    Out& flag(bool x) { return v > 7999 ? byte(x) : i32(x); }
    Out& s(const std::string& x) { byte(static_cast<unsigned>(x.size())), d += x; return *this; }
    Out& mm(double x) { return i32(static_cast<int>(x * 10000 + (x < 0 ? -0.5 : 0.5))); }
    Out& at(double x, double y) { return mm(x).mm(y); }
    Out& o(const Node* node = nullptr);
    // As many nothings as the letters say: b yes or no, 1 a byte, i four, f eight, s a text, o an object, a a row.
    Out& none(const char* fields) {
        for (const char* p = fields; *p;) {
            const char kind = *p++;
            if (kind == ' ') continue;
            int times = 0;
            while (*p >= '0' && *p <= '9') times = times * 10 + *p++ - '0';
            for (times = times ? times : 1; times > 0; --times) kind == 'b' ? flag(false) : zeros(kind == 'i' ? 4 : kind == 'f' ? 8 : kind == 'o' || kind == 'a' ? 2 : 1);
        }
        return *this;
    }
    Out& item(const Node* parent = nullptr, const Node* attributes = nullptr) { return o(parent).o(attributes).o(); }

private:
    std::map<std::string, unsigned> m_classes;
    std::map<const Node*, unsigned> m_objects;
    unsigned m_next = 1;
};
struct Node {
    std::string cls;
    std::function<void(Out&)> write;
};
inline Out& Out::o(const Node* node) {
    if (!node) return u16(0);
    if (const auto known = m_objects.find(node); known != m_objects.end()) return u16(known->second);
    if (const auto known = m_classes.find(node->cls); known != m_classes.end()) {
        u16(0x8000 | known->second);
    } else {
        u16(0xFFFF).u16(2).u16(static_cast<unsigned>(node->cls.size())), d += node->cls;
        m_classes[node->cls] = m_next++;
    }
    m_objects[node] = m_next++;
    node->write(*this);
    return *this;
}

class Maker {
public:
    Maker(bool board, int version) : m_board(board), v(version) {}

    std::string contents() {
        m_board ? board() : schematic();
        Out out(v);
        out.i32(0).i32(v);
        if (v >= 8004) out.i32(0x943e3);
        out.none("i4").o(list("CAreaArray", m_areas)).o(list("CBoardArray", m_boards)).o(list("CFreeCopperArray", m_coppers));
        if (v > 2999) out.o();
        out.o(list("CLayerArray", m_layers, "i"));
        if (v > 10003) out.o();
        out.o(list("CNetClassArray", m_classes)).o().o(list("CNetArray", m_nets, "i")).o(list("CFreePadArray", m_pads, "b2 i")).o().o(list("CFreeTextArray", m_texts)).o().o(m_spacings).none("o3");
        out.o(list("CComponentInstanceArray", m_parts)).o().o(m_defaults).none("o3").o().o().none("i o2").mm(0.25);
        if (v > 3999) out.zeros(8);
        out.mm(0.3);
        if (v > 15000) out.zeros(4);
        if (v > 16001) out.byte(0);
        out.zeros(4).flag(false).at(0, 0).o();
        if (v > 2999) out.none("s b o").flag(true).none("o6");
        if (v < 14001) {   // the grids
            out.item().zeros(4).o().zeros(8);
            out.o().none("i2 b i6 b i b i b i5 b i b8 b2 i b").item().none("i3").o().none("i2").o().none("i6 b6 i4");
            return out.d;
        }
        out.o().none("i4 o a s f").item().none("i3").o().none("i2").o().none("a").o().none("i o2");
        out.o().i32(0).s("").u16(2).mm(0.1).mm(0.1).byte(0).s("").s("").s("").none(kThermal).zeros(8).o().none("i2").o().none("a2").o().none("a").o().none("a o2");
        return out.d;
    }

private:
    using List = std::vector<const Node*>;
    static constexpr const char* kThermal = "o2 a o a o a o a 12 o";
    const bool m_board;
    const int v;
    std::deque<Node> m_nodes;
    List m_areas, m_boards, m_coppers, m_layers, m_classes, m_nets, m_pads, m_texts, m_parts;
    const Node *m_spacings = nullptr, *m_defaults = nullptr;

    Node* node(const std::string& cls, std::function<void(Out&)> write) {
        m_nodes.push_back({cls, std::move(write)});
        return &m_nodes.back();
    }
    const Node* list(const std::string& cls, const List& items, const char* tail = "") {
        return node(cls, [items, tail](Out& out) {
            out.o();
            for (const Node* one : items) out.o(one);
            out.o().none(tail);
        });
    }
    const Node* row(const std::string& cls, const List& items) {
        return node(cls, [items](Out& out) {
            out.o().u16(static_cast<unsigned>(items.size()));
            for (const Node* one : items) out.o(one);
        });
    }

    // ---- styles ----
    const Node* line(double width) {
        return node("CLineStyle", [=](Out& out) { out.item().s("line").mm(width); if (out.v > 10999) out.zeros(12); });
    }
    const Node* lettering(double high) {
        return node("CTextStyle", [=](Out& out) { out.item().s("text").mm(high).mm(0.15); if (out.v > 4999) out.none("b o a"); });
    }
    const Node* width(double wide) {
        return node("CTrackStyle", [=](Out& out) { out.item().s("track").mm(wide); });
    }
    const Node* pad(int shape, double wide, double high, double drill) {
        return node("CPadStyle", [=](Out& out) {
            out.item().s("pad").mm(wide).i32(shape).mm(drill).mm(high).o();
            if (out.v > 8999) out.flag(true).i32(0);
            if (out.v > 12000) out.none("i3 1");
            if (out.v > 17999) out.zeros(4);
        });
    }
    const Node* layer(const std::string& name, const std::string& kind, int side, int usage) {
        const Node* type = node("CLayerType", [=](Out& out) {
            const bool all = kind != "Silk Screen";
            out.item().s(kind).i32(usage).flag(all).flag(all).flag(all).flag(all).mm(kind == "Solder Resist" ? 0.05 : 0).i32(1).byte(all).flag(false);
        });
        return node("CLayer", [=](Out& out) {
            out.item().s(name).i32(side);
            if (out.v < 3000) out.s(kind).i32(usage).flag(true).zeros(40).o().zeros(4);
            else out.o(type).i32(usage).flag(true).none("i2 o b3 i b o");
        });
    }

    // ---- lines ----
    struct Corner { double x, y; int angle = 0; };
    // A run of corners, each naming the next one; a ring comes back to the first.
    const Node* shape(const std::string& cls, const std::vector<Corner>& corners, bool ring, Node* const* parent, const Node* style = nullptr, const Node* on = nullptr, const List& holes = {}) {
        Node* made = node(cls, {});
        std::vector<Node*> all;
        const std::string kind = cls == "CTrack" ? "CTrackSegment" : "CShapeSegment";
        for (std::size_t i = 0; i < corners.size(); ++i) all.push_back(node(kind, {}));
        for (std::size_t i = 0; i < corners.size(); ++i) {
            const Node* next = i + 1 < all.size() ? all[i + 1] : ring ? all[0] : nullptr;
            const Corner c = corners[i];
            all[i]->write = [=](Out& out) {
                out.at(c.x, c.y).i32(c.angle * 1000).flag(true).o(next).o(made);
                if (kind == "CTrackSegment") out.o(style).flag(false);
            };
        }
        const Node* start = all[0];
        made->write = [=](Out& out) {
            out.o(*parent).o(start).o();
            if (cls == "CTrack") { out.o().o(on); if (out.v > 8999) out.flag(false).byte(0); return; }
            if (out.v > 12001) { for (const Node* one : holes) out.o(one); out.o(); }
        };
        return made;
    }
    // Something with a shape: `rest` writes what the class has after it.
    const Node* drawn(const std::string& cls, const std::string& shapeClass, const std::vector<Corner>& corners, bool ring, bool filled, double pen, const std::vector<std::vector<Corner>>& holes, std::function<void(Out&)> rest) {
        Node* made = node(cls, {});
        m_parents.push_back(made);
        Node* const* parent = &m_parents.back();
        List cut;
        for (const auto& hole : holes) cut.push_back(shape("CDesignCutout", hole, true, parent));
        const Node *of = shape(shapeClass, corners, ring, parent, nullptr, nullptr, cut), *style = line(pen);
        made->write = [=](Out& out) {
            out.item().o(style).flag(filled).o(of);
            if (out.v > 12000) out.o();
            if (out.v >= 8000) out.zeros(16);
            rest(out);
        };
        return made;
    }
    std::deque<Node*> m_parents;
    static std::vector<Corner> box(double x1, double y1, double x2, double y2) { return {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}}; }
    const Node* copper(const std::vector<Corner>& corners, bool ring, bool filled, double pen, const Node* on) {
        return drawn("CFreeCopper", "CDesignShape", corners, ring, filled, pen, {}, [=](Out& out) {
            out.o(on).o();
            if (out.v > 3999) out.i32(0).flag(false).i32(0).flag(false).flag(false);
        });
    }

    // ---- points and texts ----
    static void point(Out& out, double x, double y, const Node* style, const Node* net, int angle = 0) {
        out.item().at(x, y).o(style).o(net).i32(angle * 1000);
        if (out.v > 8999) out.flag(false).zeros(12);
    }
    const Node* freePad(double x, double y, const Node* style, int number, const Node* on, int angle = 0) {
        return node("CFreePad", [=](Out& out) {
            point(out, x, y, style, nullptr, angle);
            out.o(on);
            if (out.v < 10003) out.o().o().i32(number);
            else out.o().i32(number).zeros(4);
        });
    }
    static void where(Out& out, double x, double y, const Node* style, const Node* on, bool mirrored, int angle) {
        out.o(style).flag(mirrored).at(x, y).i32(angle * 1000).o(on).i32(0);
        if (out.v > 18999) out.zeros(9).o();
    }
    const Node* freeText(const std::string& text, double x, double y, const Node* style, const Node* on) {
        return node("CFreeText", [=](Out& out) {
            out.item();
            if (out.v > 16000) where(out, x, y, style, on, false, 0), out.s(text).flag(false);
            else out.s(text).at(x, y).flag(false).i32(0).o(style).o(on);
        });
    }

    // ---- parts ----
    struct Kind {
        const Node *component = nullptr, *board = nullptr, *sheet = nullptr;
        List pads;
    };
    const Node* symbol(const std::string& name, const List& shapes, const List& pads, const Node* style, const Node* on) {
        const Node *a = list("CFreeCopperArray", shapes), *b = list("CFreePadArray", pads, "b2 i");
        return node("CSymbol", [=](Out& out) {
            out.i32(out.v).item();
            if (out.v < 8004) {
                out.s(name).o(a).o(b).o().at(0, 0).zeros(4);
                out.item().at(0, 2).o(style).o(on).i32(0).flag(false);   // where its name stands
                return;
            }
            out.o(a).o(b).o().s(name).o().at(0, 0).zeros(4).o();
            out.item().none("s b i2 b i2 b i b2 i5 b3").o().none("i2").flag(false).zeros(16).o().s("").byte(0);
        });
    }
    // `pins`: the names of the pins in the order of their pads; without a package a part is a sign on the sheet.
    const Node* component(const std::string& name, const std::string& package, const std::vector<std::string>& pins) {
        const Node* gate = node("CGate", [=](Out& out) {
            out.item().s(name).i32(static_cast<int>(pins.size()));
            for (const std::string& one : pins) out.s("P" + one);
            out.s("");
        });
        List joined;
        for (std::size_t i = 0; i < pins.size(); ++i) {
            const std::string number = pins[i];
            joined.push_back(node("CGatePin", [=](Out& out) { out.item().s(package.empty() ? "" : std::to_string(i + 1)).s(number).s(""); }));
        }
        const Node* table = row("CGatePinArray", joined);
        const Node* map = node("CGateMap", [=](Out& out) {
            out.item();
            if (out.v > 8999) { out.o(table); return; }
            out.i32(static_cast<int>(pins.size()));
            for (std::size_t i = 0; i < pins.size(); ++i) out.i32(package.empty() ? -1 : static_cast<int>(i) + 1);
        });
        const Node *gates = row("CGateArray", {gate}), *maps = row("CGateMapArray", {map});
        const Node* sheet = node("CScmComponent", [=](Out& out) {
            out.i32(out.v).item();
            if (out.v < 8004) { out.s(name).s("own").o(gates).s("X").s("A part"); return; }
            out.s("own").s(name).o(gates).s("X").s("A part").zeros(4).s("").byte(0).zeros(4);
        });
        const Node* board = node("CPcbComponent", [=](Out& out) { out.i32(out.v).item().s(package).s(package).o(maps).s("").zeros(4).s(""); });
        return node("CComponent", [=](Out& out) { out.item().o(board).o(sheet); });
    }
    struct Net {
        std::string name;
        Node* node = nullptr;
        List nodes, wires;
    };
    std::deque<Net> m_known;
    Net& net(const std::string& name) {
        m_known.push_back({name, node("CNet", {}), {}, {}});
        Net& made = m_known.back();
        made.node->write = [this, &made](Out& out) {
            out.item().s(made.name).o(list("CConnectionArray", made.wires)).o(list("CNodeArray", made.nodes)).o(m_classes.empty() ? nullptr : m_classes[0]).flag(false).i32(0);
            if (out.v > 8999) out.flag(false).zeros(8);
        };
        m_nets.push_back(made.node);
        return made;
    }
    const Node* joint(Net& on, const Node* what, double x, double y) {
        const Node* own = on.node;
        const Node* made = node("CNode", [=](Out& out) { out.item(own).o(what).o().at(x, y); });
        on.nodes.push_back(made);
        return made;
    }
    void way(Net& on, const Node* from, const Node* to, const std::vector<Corner>& corners, const Node* style, const Node* layer) {
        Node* made = node("CConnection", {});
        m_parents.push_back(made);
        const Node* track = shape("CTrack", corners, false, &m_parents.back(), style, layer);
        made->write = [=](Out& out) { out.item().o(from).o(to).o(track); };
        on.wires.push_back(made);
    }
    // Places a part; its pads are on the nets given, nullptr for none. Returns the nodes.
    std::vector<const Node*> place(const std::string& reference, const std::string& value, const Node* component, const Node* symbol, const List& pads, const std::vector<Net*>& nets, double x, double y, int turn, bool mirrored,
                                   const Node* style, const Node* on) {
        List instances;
        std::vector<const Node*> joints;
        for (std::size_t i = 0; i < pads.size(); ++i) {
            Node* one = node("CPadInstance", {});
            const Node *at = nets[i] ? joint(*nets[i], one, 0, 0) : nullptr, *of = pads[i];
            one->write = [=](Out& out) {
                out.item().o(at).o(of).none("o2");
                if (out.v < 9000) out.o();
                else out.zeros(12);
            };
            instances.push_back(one), joints.push_back(at);
        }
        const Node* all = list("CPadInstanceArray", instances);
        const Node* name = node(v < 10003 ? "CSymbolName" : "CValuePosition", [=](Out& out) {
            out.item(), where(out, x, y + 3, style, on, mirrored, 0);
            if (out.v < 10003) return;
            out.i32(0x1).zeros(4).byte(1).s("");
        });
        const Node* names = list("CValuePositionArray", {name});
        const Node* placed = node("CSymbolInstance", [=, this](Out& out) {
            out.item().at(x, y).o(symbol).o().o(all).o().o(out.v < 10003 ? name : names).i32(turn * 1000).i32(m_board ? -1 : 0).flag(mirrored);
            if (out.v > 2999) out.flag(true).flag(false).zeros(8);
        });
        const Node* word = node("CAttributeName", [](Out& out) { out.item().s("Value"); if (out.v > 8000) out.s("").zeros(4); });
        const Node* said = node("CAttribute", [=](Out& out) { out.item().o(word).s(value).flag(true); });
        const Node *more = value.empty() ? nullptr : list("CAttributeArray", {said}, "o"), *symbols = list("CSymbolInstanceArray", {placed});
        m_parts.push_back(node("CComponentInstance", [=](Out& out) {
            out.item(nullptr, more).o(component).s(reference).o(symbols);
            if (out.v < 10003) out.flag(false).flag(true).flag(false).flag(false);
            else out.i32(0x11).zeros(4).i32(0).none("o2");
        }));
        return joints;
    }

    void board() {
        const Node *top = layer("Top", "Electrical", 0, 2), *bottom = layer("Bottom", "Electrical", 1, 2), *silk = layer("Top Silk", "Silk Screen", 0, 4), *back = layer("Bottom Silk", "Silk Screen", 1, 4),
                   *mask = layer("Top Resist", "Solder Resist", 0, 4), *all = layer("[All]", "Set", 3, 1);
        m_layers = {top, bottom, silk, back, mask, all};
        const Node *thin = width(0.2), *thick = width(0.4), *hole = pad(0, 0.8, 0.8, 0.4), *letters = lettering(1.6);
        m_classes = {node("CNetClass", [=](Out& out) {
            out.item().s("Signal").i32(0).o(thick).o(thin).o(hole);
            if (out.v > 13001) out.zeros(14).none(kThermal).zeros(9);
        })};
        m_defaults = node("CDefaults", [=](Out& out) {
            out.item().none(out.v > 12000 ? "o4" : "o3").o(letters).none("o s5 o b4").s("").s("Signal");
            if (out.v > 12000) out.none("o4 s i3 b i2 b s o b s o3 s o s o2 s i3 o2 s 1 i3 o2 s s 12 o4 s o6 s3 i3 1 i2 13 s 1 s i2 i s 1 i2 1 s i2 13");
        });
        m_spacings = node("CDesignSpacings", [](Out& out) {
            out.item();
            if (out.v < 15000) { for (int i = 0; i < 20; ++i) out.mm(0.2); return; }
            out.byte(1).u16(3);
            for (const int key : {0x20002, 0x40002, 0x100002}) out.i32(key).mm(0.2);
            out.o();
        });
        m_boards = {drawn("CBoard", "CDesignShape", box(0, 0, 40, 30), true, false, 0.1, v > 12001 ? std::vector<std::vector<Corner>>{box(30, 20, 34, 24)} : std::vector<std::vector<Corner>>{}, [](Out& out) {
            if (out.v > 5999) out.flag(false).zeros(4);
        })};
        Net &gnd = net("GND"), &sig = net("SIG");
        const Node *land = pad(2, 1, 1.4, 0), *round = pad(0, 1.8, 1.8, 1);
        const List two = {freePad(-1, 0, land, 1, top), freePad(1, 0, land, 2, top)}, three = {freePad(-2.54, 0, round, 1, all), freePad(0, 0, round, 2, all), freePad(2.54, 0, round, 3, all)};
        const Node* resistor = symbol("0805", {copper(box(-1.8, -1, 1.8, 1), true, false, 0.15, silk)}, two, letters, silk);
        const Node* header = symbol("HDR3", {copper({{1, 2, 180}, {-1, 2, 180}}, true, false, 0.15, silk)}, three, letters, silk);
        const Node *r = component("RES", "0805", {"1", "2"}), *j = component("HEADER", "HDR3", {"1", "2", "3"});
        const auto at = place("R1", "10k", r, resistor, two, {&gnd, &sig}, 10, 10, 0, false, letters, silk);
        const auto to = place("J1", "", j, header, three, {&sig, &gnd, nullptr}, 25, 10, 0, true, letters, back);
        const Node* via = node("CVia", [=](Out& out) { point(out, 15, 10, hole, nullptr); if (out.v > 8999) out.flag(false).o().zeros(out.v > 17000 ? 1 : 0); });
        const Node* change = joint(sig, via, 15, 10);
        way(sig, at[1], change, {{11, 10}, {15, 10}}, thin, top);
        way(sig, change, to[0], {{15, 10}, {15, 5, 90}, {17, 3}, {27.54, 3}, {27.54, 10}}, thin, bottom);
        const Node* around = drawn("CArea", "CDesignShape", box(2, 2, 38, 28), true, true, 0.2, {}, [=, this](Out& out) {
            out.o(bottom);
            if (out.v < 4000) return;
            out.i32(1).o(m_known[0].node).o().i32(5).zeros(5).s("pour").none(kThermal);
        });
        if (v > 8000) m_areas = {around};
        else way(gnd, at[0], to[1], {{9, 10}, {9, 15}, {25, 15}, {25, 10}}, thick, top);
        m_texts = {freeText("REV A", 4, 25, letters, silk)};
        m_pads = {freePad(3, 3, pad(0, 3, 3, 3), 0, all)};
    }

    void schematic() {
        const Node *sheet = layer("Schematic", "Schematic", 0, 4), *letters = lettering(2.5), *thin = width(0.2), *dot = pad(0, 0.5, 0.5, 0);
        m_layers = {sheet};
        Net &gnd = net("GND"), &sig = net("SIG"), &own = net("N0003");
        const List two = {freePad(-7.62, 0, dot, 1, sheet), freePad(7.62, 0, dot, 2, sheet)}, three = {freePad(0, 5.08, dot, 1, sheet), freePad(0, 0, dot, 2, sheet), freePad(0, -5.08, dot, 3, sheet)}, one = {freePad(0, 0, dot, 1, sheet)};
        const Node* resistor = symbol("R", {copper(box(-5.08, -1.27, 5.08, 1.27), true, true, 0.2, sheet), copper({{-7.62, 0}, {-5.08, 0}}, false, false, 0.2, sheet), copper({{5.08, 0}, {7.62, 0}}, false, false, 0.2, sheet)}, two, letters, sheet);
        const Node* header = symbol("J", {copper(box(2.54, -7.62, 10.16, 7.62), true, false, 0.2, sheet)}, three, letters, sheet);
        const Node* ground = symbol("GND", {copper({{-2, -2.54}, {2, -2.54}}, false, false, 0.3, sheet), copper({{0, 0}, {0, -2.54}}, false, false, 0.2, sheet)}, one, letters, sheet);
        const Node *r = component("RES", "0805", {"1", "2"}), *j = component("HEADER", "HDR3", {"1", "2", "3"}), *sign = component("Ground", "", {"1"});
        const auto a = place("R1", "10k", r, resistor, two, {&gnd, &sig}, 50.8, 50.8, 0, false, letters, sheet);
        const auto b = place("J1", "", j, header, three, {&sig, &gnd, &own}, 101.6, 45.72, 0, false, letters, sheet);
        const auto g = place("GND1", "", sign, ground, one, {&gnd}, 38.1, 38.1, 0, false, letters, sheet), h = place("GND2", "", sign, ground, one, {&gnd}, 91.44, 38.1, 0, false, letters, sheet);
        const auto end = [&](Net& on, double x, double y) { return joint(on, node("CJunction", [=](Out& out) { point(out, x, y, dot, nullptr); }), x, y); };
        way(gnd, a[0], g[0], {{43.18, 50.8}, {38.1, 50.8}, {38.1, 38.1}}, thin, sheet);
        way(sig, a[1], b[0], {{58.42, 50.8}, {101.6, 50.8}}, thin, sheet);
        way(gnd, b[1], h[0], {{101.6, 45.72}, {91.44, 45.72}, {91.44, 38.1}}, thin, sheet);
        way(own, b[2], end(own, 96.52, 40.64), {{101.6, 40.64}, {96.52, 40.64}}, thin, sheet);
        m_texts = {freeText("A lamp", 40, 80, letters, sheet)};
    }
};

inline std::string file(bool board, int version) {
    return compoundFile({{"Contents", Maker(board, version).contents()}, {"\x05" "FileType", std::string(board ? "PCB Design" : "Schematic Design") + "\r\n"}});
}
inline std::string board(int version = 20000) { return file(true, version); }
inline std::string schematic(int version = 20000) { return file(false, version); }
// Two lists of names, each with two texts of its own.
inline std::string project(const std::string& board, const std::string& sheet) {
    std::deque<Node> nodes;
    const auto entry = [&](const std::string& name) {
        nodes.push_back({"CProjectItem", [name](Out& out) { out.i32(0).s(name).s(""); }});
        return &nodes.back();
    };
    Out out(1);
    out.i32(0).i32(1).u16(1).o(entry(board)).u16(1).o(entry(sheet));
    return out.d;
}

}  // namespace easypc_sample
