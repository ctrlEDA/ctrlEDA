// A small design as OrCAD Capture saves it, made in the tests themselves: the files of now, and those from before 2003.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "compound_file.h"

namespace orcad_sample {

class Design {
public:
    explicit Design(bool old) : m_old(old) {}

    // The top sheet: R1 from IN to MID (once spelled Mid), a ground, and a block of the sheet "Child" twice. In the child: a
    // resistor from its port SIG to the ground.
    std::string bytes() {
        const std::string top = page("Main", wire(1, 11, 100, 100, 200, 100, "IN") + wire(2, 12, 240, 100, 400, 100, "MID") + wire(3, 12, 300, 300, 400, 300, "Mid") + wire(4, 13, 300, 500, 400, 500, "MID2"),
                                     4, {{11, "IN"}, {12, "MID"}, {13, "MID2"}},
                                     part(100, "R1", 200, 90, {{200, 100, 1, 11}, {240, 100, 2, 12}}) + block(200, "First", 400, 280, 400, 300) + block(201, "Second", 400, 480, 400, 500), 3, "", 0, "", 0);
        const std::string child = page("Inside", wire(5, 21, 0, 100, 100, 100, "SIG") + wire(6, 22, 140, 100, 200, 100, "GND"), 2, {{21, "SIG"}, {22, "GND"}},
                                       part(300, "R2", 100, 90, {{100, 100, 5, 21}, {140, 100, 6, 22}}), 1, sign(23, "PORTLEFT-L", "SIG", 0, 90, -30, 90, 0, 110), 1, sign(37, "GND", "GND", 190, 100, 190, 100, 210, 110) + std::string(5, '\0'), 1);
        const std::string tree = hierarchy();
        const std::string views = "Views/Main/";
        return compoundFile({{"Library", library()}, {"Cache", cache()}, {views + "Pages/Main", top}, {views + "Schematic", order("Main", {"Main"})}, {views + "Hierarchy/Hierarchy", tree},
                             {"Views/Child/Pages/Inside", child}, {"Views/Child/Schematic", order("Child", {"Inside"})}});
    }

private:
    bool m_old;
    std::vector<std::string> m_strings{"", "SIG", "GND", "10k", "PCB Footprint", "R_0402", "Name"};

    static std::string number(std::uint32_t value, int size) {
        std::string made;
        for (int i = 0; i < size; ++i) made += static_cast<char>((value >> (8 * i)) & 0xFF);
        return made;
    }
    static std::string u8(int v) { return number(static_cast<std::uint32_t>(v), 1); }
    static std::string u16(int v) { return number(static_cast<std::uint32_t>(v), 2); }
    static std::string u32(int v) { return number(static_cast<std::uint32_t>(v), 4); }
    static std::string text(const std::string& words) { return u16(static_cast<int>(words.size())) + words + '\0'; }
    static std::string zeros(int count) { return std::string(static_cast<std::size_t>(count), '\0'); }
    std::string string(const std::string& words) {
        std::size_t i = 0;
        while (i < m_strings.size() && m_strings[i] != words) ++i;
        return m_old ? u16(static_cast<int>(i)) : u32(static_cast<int>(i));
    }
    // `stops`: where in the body the inner heads end, from its start; -1 its end. The outermost is always the end.
    std::string thing(int type, const std::string& body, int longs, std::vector<int> stops = {}, const std::string& fields = "", int count = 0) const {
        const std::string brief = u8(type) + u16(count) + fields;
        if (m_old) return brief + body;
        const int head = 9 * longs + static_cast<int>(brief.size()) + 8, all = head + static_cast<int>(body.size());
        std::string made;
        for (int i = 0; i < longs; ++i) {
            const int stop = i == 0 || i > static_cast<int>(stops.size()) || stops[static_cast<std::size_t>(i) - 1] < 0 ? all : head + stops[static_cast<std::size_t>(i) - 1];
            made += u8(type) + u32(stop - 9 * i - 9) + zeros(4);
        }
        return made + brief + "\xFF\xE4\x5C\x39" + zeros(4) + body;
    }
    std::string drawing(int type, const std::string& body) const { return m_old ? u8(type) + body : u8(type) + u8(type) + u32(static_cast<int>(body.size()) + 8) + zeros(4) + body; }
    std::string pin(const std::string& name, int bodyX, int bodyY, int x, int y) const {
        return thing(26, text(name) + u32(bodyX) + u32(bodyY) + u32(x) + u32(y) + u16(0) + zeros(2) + u32(4) + u8(26) + zeros(3) + u16(0), 2);
    }
    // A symbol: its drawings, its box, its pins. `type` 24 is a part and has a tail.
    std::string symbol(int type, const std::string& name, const std::string& drawings, int count, std::initializer_list<int> box, const std::vector<std::string>& pins) const {
        std::string face = text(name) + text("LIB.OLB") + u32(48) + u16(count) + drawings;
        for (const int one : box) face += u16(one);
        const int boxed = static_cast<int>(face.size());
        face += u16(static_cast<int>(pins.size()));
        for (const std::string& one : pins) face += one;
        face += u16(0);
        const int tail = static_cast<int>(face.size());
        if (type != 24) return thing(type, face, 4, {boxed, boxed, boxed});
        return thing(type, face + text("") + text("") + text("R") + text("") + u16(1), 5, {tail, tail, tail, boxed});
    }
    std::string line(int x1, int y1, int x2, int y2) const { return drawing(41, u32(x1) + u32(y1) + u32(x2) + u32(y2) + u32(5) + u32(3)); }

    std::string library() const {
        std::string made = std::string("OrCAD Windows Design") + zeros(12) + u16(m_old ? 2 : 3) + u16(m_old ? 0 : 2) + zeros(12) + u16(2) + number(static_cast<std::uint32_t>(-9), 4) + zeros(56) + u16(1) + u16(1) + zeros(8);
        for (int i = 0; i < 8; ++i) made += text("Field");
        made += zeros(156) + (m_old ? u16(static_cast<int>(m_strings.size())) : u32(static_cast<int>(m_strings.size())));
        for (const std::string& one : m_strings) made += text(one);
        return made + u16(0) + zeros(8) + text("MAIN");
    }
    std::string cache() const {
        const auto entry = [&](int type, const std::string& name, const std::string& body) { return text(name) + u16(1) + text("LIB.OLB") + zeros(8) + u8(type) + u8(0) + body; };
        const std::string box = drawing(40, u32(10) + u32(0) + u32(30) + u32(20) + u32(5) + u32(3) + u32(1) + u32(0));
        std::string device = text("") + text("R?") + u16(2) + text("1") + u8(0) + text("2") + u8(0);
        const std::string package = text("R") + text("LIB.OLB") + text("R") + text("") + text("R_0402") + u16(1) + thing(32, device, 2);
        std::string made = u16(0) + u16(2);
        made += entry(33, "GND", symbol(33, "GND", line(0, 5, 20, 5), 1, {0, 0, 20, 10}, {pin("GND", 10, 5, 10, 0)}));
        made += entry(34, "PORTLEFT-L", symbol(34, "PORTLEFT-L", line(0, 10, 20, 10), 1, {0, 0, 30, 20}, {pin("PORT", 20, 10, 30, 10)}));
        made += u16(1) + entry(24, "R.Normal", symbol(24, "R.Normal", box, 1, {0, 0, 40, 20}, {pin("A", 10, 10, 0, 10), pin("B", 30, 10, 40, 10)}));
        return made + u16(0) + u16(1) + entry(31, "R", thing(31, package, 3));
    }

    std::string wire(int id, int net, int x1, int y1, int x2, int y2, const std::string& alias) const {
        const std::string name = thing(49, u32(x1) + u32(y1) + u32(48) + u32(0) + u32(0) + text(alias), 2);
        return thing(20, u32(id) + u32(net) + u32(48) + u32(x1) + u32(y1) + u32(x2) + u32(y2) + u8(0) + u16(1) + name + u16(0) + (m_old ? "" : u32(3) + u32(5)), 2);
    }
    struct Place { int x, y, wire, net; };
    std::string pins(const std::vector<Place>& all) const {
        std::string made = u16(static_cast<int>(all.size()));
        for (std::size_t i = 0; i < all.size(); ++i) made += thing(16, u16(static_cast<int>(i) + 1) + u16(all[i].x) + u16(all[i].y) + u32(all[i].wire) + u32(all[i].net) + u16(0), 2);
        return made;
    }
    std::string part(int id, const std::string& reference, int x, int y, const std::vector<Place>& all) {
        const std::string empty = string(""), value = string("10k"), fields = string("PCB Footprint") + string("R_0402");
        return thing(13, empty + empty + (m_old ? zeros(4) : "") + text("R.Normal") + u32(id) + zeros(8) + u16(x) + u16(y) + u8(48) + u8(0) + zeros(2) + u16(0) + zeros(1) + text(reference) + value + zeros(m_old ? 6 : 10) + pins(all) + text("R") + u16(0), 4, {}, fields, 1);
    }
    std::string block(int id, const std::string& name, int x, int y, int pinX, int pinY) {
        const std::string empty = string("");
        std::string made = empty + empty + (m_old ? zeros(4) : "") + text("") + u32(id) + zeros(8) + u16(x) + u16(y) + u8(48) + u8(0) + zeros(2) + u16(0) + u8(24);
        made += symbol(24, "", "", 0, {0, 0, 100, 60}, {pin("SIG", 0, 20, 0, 20)});
        const int behind = static_cast<int>(made.size());
        made += text(name) + (m_old ? empty + empty + empty + empty : zeros(14)) + pins({{pinX, pinY, 0, 0}});
        return thing(12, made, 3, {behind, behind});
    }
    std::string sign(int type, const std::string& face, const std::string& name, int x, int y, int x1, int y1, int x2, int y2) {
        const std::string made = string(name) + string("") + (m_old ? zeros(4) : "") + text(face) + u32(500 + x) + u16(y) + u16(x) + u16(y2) + u16(x2) + u16(x1) + u16(y1) + u8(48) + u8(0) + zeros(2) + u16(0) + u8(0);
        return thing(type, made + (type == 23 ? zeros(9) : ""), type == 23 ? 3 : 2);
    }
    std::string page(const std::string& name, const std::string& wires, int wireCount, const std::vector<std::pair<int, std::string>>& nets, const std::string& parts, int partCount, const std::string& ports, int portCount,
                     const std::string& supplies, int supplyCount) const {
        std::string body = text(name) + text("A") + zeros(156) + u16(0) + u16(0) + u16(0) + u16(static_cast<int>(nets.size()));
        for (const auto& [id, called] : nets) body += text(called) + u32(id);
        body += u16(wireCount) + wires + u16(partCount) + parts + u16(portCount) + ports + u16(supplyCount) + supplies + u16(0) + u16(0) + u16(0) + u16(0);
        return thing(10, body, 2);
    }
    std::string order(const std::string& folder, const std::vector<std::string>& pages) const {
        std::string body = text(folder) + zeros(4) + u16(static_cast<int>(pages.size()));
        for (const std::string& one : pages) body += text(one);
        return thing(9, body, 1);
    }
    // Each use of the child has a reference of its own for its resistor.
    std::string hierarchy() const {
        const auto use = [&](int id, const std::string& folder, const std::string& reference, const std::string& inner) {
            return thing(0x42, u32(1000 + id) + u32(id) + (m_old ? "" : u8(0x42) + zeros(8)) + text(folder) + text(reference) + (m_old ? u16(0) : u32(0)) + u16(0) + inner, 1);
        };
        const auto scope = [&](const std::string& uses, int count) { return u16(0) + u16(0) + (m_old ? "" : u32(0)) + u16(count) + uses; };
        const std::string none = scope("", 0);
        const std::string all = use(100, "", "R1", none) + use(200, "Child", "First", scope(use(300, "", "R2", none), 1)) + use(201, "Child", "Second", scope(use(300, "", "R3", none), 1));
        return (m_old ? "" : u8(0x42) + u32(99) + zeros(4)) + text("Main") + zeros(m_old ? 5 : 7) + u16(0) + scope(all, 3);
    }
};

inline std::string design(bool old = false) { return Design(old).bytes(); }

}  // namespace orcad_sample
