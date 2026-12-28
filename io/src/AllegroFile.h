// The binary file of Allegro: a head, a table of strings, then things one after another, each a whole number of
// 32-bit words that begins with a byte for its kind. What the words of each kind are is listed below for all
// versions; the layout was found out by the authors of the importer of KiCad (GPL v3) and is told in its FORMAT.md.
#pragma once

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ctrleda::io::allegro {

[[noreturn]] inline void damaged() { throw std::runtime_error("The board of Allegro cannot be read: the file is damaged"); }

struct Thing {
    std::uint8_t kind = 0;
    std::size_t at = 0;   // of its first byte in the file
};

// Of one shape of a padstack: on a copper layer, in the mask or in the paste.
struct PadShapeOf {
    int type = 0;
    std::int32_t width = 0, height = 0, radius = 0, x = 0, y = 0;
    std::uint32_t shape = 0;
    bool operator==(const PadShapeOf&) const = default;
};
struct Padstack {
    std::string name;
    int start = 0, layers = 0;
    std::int32_t drill = 0, slotX = 0, slotY = 0;
    bool plated = false;
    bool innerWhereUsed = false;   // inner layers nothing comes to have no pad ("suppress unconnected internal pads")
    std::vector<PadShapeOf> pads, reliefs;   // by copper layer from `start`: the copper, and the room a pour leaves
    PadShapeOf maskTop, maskBottom, pasteTop, pasteBottom;
};

class File {
public:
    struct List { std::uint32_t tail = 0, head = 0; };

    explicit File(const std::string& bytes) : m_bytes(bytes) {
        if (bytes.size() < 0x1200) damaged();
        const std::uint32_t magic = u32(0);
        version = versionOf(magic);
        if (version == 0) throw std::runtime_error("This is no board of Allegro, or of a version that is not known");
        if (version < 160) throw std::runtime_error("This board was saved by an Allegro older than 16.0. Open it in Allegro 16 or later, save it and import that file");
        if (bytes.size() < u32(32)) damaged();   // its own size is in the head
        layouts();
        readHead();
        readStrings();
        readThings();
    }

    static int versionOf(std::uint32_t magic) {
        switch (magic & 0xFFFFFF00u) {
            case 0x00130000: return 160;
            case 0x00130200: return 161;
            case 0x00130400: case 0x00130500: return 162;
            case 0x00130C00: return 164;
            case 0x00131000: return 165;
            case 0x00131500: return 166;
            case 0x00140400: case 0x00140500: case 0x00140600: case 0x00140700: return 172;
            case 0x00140900: case 0x00140E00: return 174;
            case 0x00141500: return 175;
            case 0x00150000: return 180;
            case 0x00150200: return 181;
            case 0x00160100: return 190;
            default: break;
        }
        const std::uint32_t top = magic >> 24;
        if ((magic >> 16) >= 0x000F && (magic >> 16) <= 0x0012) return 150;
        return top >= 0x0F && top <= 0x12 && (magic & 0x00FF0000u) == 0 ? 150 : 0;   // written the other way round
    }

    int version = 0;
    int units = 1;                     // 1 mils, 2 inches, 3 mm, 4 cm, 5 um
    std::uint32_t divisor = 1;
    enum Lists { Unassigned, Components, PinDefs, Shapes, Graphics, Nets, Padstacks, Areas, L8, Footprints, Texts, Drcs, Sets, L13, Films, Tables, PinDefs2, L17, Files, Defs, L20, L21, Drcs2 };
    List lists[24];
    std::uint32_t layerMap[28] = {};   // the list of layers of each class
    std::vector<Thing> things;

    const std::string& text(std::uint32_t id) const {
        static const std::string none;
        const auto found = m_strings.find(id);
        return found == m_strings.end() ? none : found->second;
    }
    const Thing* find(std::uint32_t key) const {
        const auto found = key == 0 ? m_keys.end() : m_keys.find(key);
        return found == m_keys.end() ? nullptr : &things[found->second];
    }
    const Thing* find(std::uint32_t key, int kind) const {
        const Thing* thing = find(key);
        return thing && thing->kind == kind ? thing : nullptr;
    }
    std::uint8_t byte(const Thing& thing, int i) const { return static_cast<std::uint8_t>(m_bytes[thing.at + static_cast<std::size_t>(i)]); }
    // The word of that name; 0 when this version has none.
    std::uint32_t word(const Thing& thing, std::string_view name, int plus = 0) const {
        for (const auto& [known, place] : m_layouts[thing.kind]) if (known == name) return u32(thing.at + 4 * static_cast<std::size_t>(place + plus));
        return 0;
    }
    std::int32_t number(const Thing& thing, std::string_view name, int plus = 0) const { return static_cast<std::int32_t>(word(thing, name, plus)); }
    double real(const Thing& thing, std::string_view name) const {
        const std::uint64_t both = (static_cast<std::uint64_t>(word(thing, name)) << 32) | word(thing, name, 1);
        double value = 0;
        std::memcpy(&value, &both, sizeof value);
        return value;
    }
    // The things of a chain, up to `tail`; it goes on by the word `next`.
    std::vector<const Thing*> chain(std::uint32_t head, std::uint32_t tail, std::string_view next = "next") const {
        std::vector<const Thing*> all;
        std::unordered_set<std::uint32_t> seen;
        for (std::uint32_t key = head; key != 0 && key != tail && seen.insert(key).second;) {
            const Thing* thing = find(key);
            if (!thing) break;
            all.push_back(thing);
            key = word(*thing, next);
        }
        return all;
    }
    std::vector<const Thing*> chain(Lists which) const { return chain(lists[which].head, lists[which].tail); }

    // ---- kinds whose words need more than a list of names ----

    // A property of a chain of them: a number, or a text.
    struct Property { int code = 0; bool isText = false; std::uint32_t number = 0; std::string text; };
    std::vector<Property> properties(std::uint32_t head, std::uint32_t owner) const {
        std::vector<Property> all;
        for (const Thing* thing : chain(head, owner)) {
            if (thing->kind != 0x03) continue;
            Property one;
            one.code = u16(thing->at + 2);
            const std::size_t form = thing->at + (version >= 172 ? 16 : 12), data = form + (version >= 172 ? 8 : 4);
            const int type = static_cast<std::uint8_t>(m_bytes[form]);
            if (isText(type)) one.isText = true, one.text = fixedText(data, u16(form + 2));
            else if (type != 0x65) one.number = u32(data);
            all.push_back(one);
        }
        return all;
    }
    // What a text says, and its size: the string is a thing of its own.
    std::string words(const Thing& wrapper) const {
        const Thing* string = find(word(wrapper, "string"), 0x31);
        return string ? fixedText(string->at + (version >= 174 ? 28 : 24), u16(string->at + 22)) : std::string();
    }
    struct Letters { std::int32_t height = 0, width = 0, pen = 0; };
    std::vector<Letters> fonts() const {
        std::vector<Letters> all;
        for (const Thing* table : chain(Defs)) {
            if (table->kind != 0x36 || u16(table->at + 2) != 0x08) continue;
            const std::size_t size = defSize(0x08);
            std::size_t at = table->at + defHead();
            for (std::uint32_t i = 0; i < defCount(*table); ++i, at += size) {
                const std::size_t pen = at + (version >= 174 && version < 190 ? 32 : 28);
                all.push_back({static_cast<std::int32_t>(u32(at + 8)), static_cast<std::int32_t>(u32(at + 12)), static_cast<std::int32_t>(u32(pen))});
            }
            break;
        }
        return all;
    }
    // Names in a table of definitions, that constraint sets before 17.2 are called by.
    std::string definedName(std::uint32_t index) const {
        for (const Thing* table : chain(Defs)) {
            if (table->kind == 0x36 && u16(table->at + 2) == 0x03 && index < defCount(*table)) return fixedText(table->at + defHead() + index * defSize(0x03), version >= 172 ? 64 : 32);
        }
        return {};
    }
    struct LayerName { std::string name; std::uint32_t flags = 0; };
    std::vector<LayerName> layerList(std::uint32_t key) const {
        std::vector<LayerName> all;
        const Thing* list = find(key, 0x2A);
        if (!list) return all;
        std::size_t at = list->at + (version >= 174 ? 8 : 4);
        for (int i = 0; i < u16(list->at + 2); ++i, at += version >= 165 ? 12 : 36) {
            if (version >= 165) all.push_back({text(u32(at)), u32(at + 4)});
            else all.push_back({fixedText(at, 32), u32(at + 32)});
        }
        return all;
    }
    std::vector<std::uint32_t> pointers(const Thing& array) const {
        std::vector<std::uint32_t> all;
        for (std::uint32_t i = 0; i < word(array, "count"); ++i) all.push_back(u32(array.at + (version >= 174 ? 32 : 28) + 4 * static_cast<std::size_t>(i)));
        return all;
    }
    // The first layer of a constraint set, 14 numbers.
    std::vector<std::int32_t> constraints(const Thing& set) const {
        std::vector<std::int32_t> all;
        if (u16(set.at + 22) == 0) return all;
        for (std::size_t i = 0; i < 12; ++i) all.push_back(static_cast<std::int32_t>(u32(set.at + 24 + 4 * i)));
        return all;
    }
    Padstack padstack(const Thing& thing) const {
        Padstack made;
        made.name = text(u32(thing.at + 12));
        made.start = byte(thing, 3);
        const std::size_t h = thing.at + 16;
        const bool late = version >= 172;
        made.layers = padLayers(thing);
        if (late) made.plated = (static_cast<std::uint8_t>(m_bytes[h + 14]) & 0x20) != 0, made.innerWhereUsed = (static_cast<std::uint8_t>(m_bytes[h + 14]) & 0x01) != 0, made.drill = i32(h + 48), made.slotX = i32(h + 60), made.slotY = i32(h + 64);
        else made.plated = (static_cast<std::uint8_t>(m_bytes[h + 25]) & 0x01) != 0, made.drill = i32(h), made.slotX = i32(h + 56), made.slotY = i32(h + 60);
        std::size_t at = thing.at + padHead();
        const std::size_t step = late ? 36 : 28;
        const auto shape = [&](std::size_t index) {
            const std::size_t p = at + index * step;
            PadShapeOf one;
            one.type = static_cast<std::uint8_t>(m_bytes[p]);
            if (late) one.width = i32(p + 8), one.height = i32(p + 12), one.radius = i32(p + 16), one.x = i32(p + 20), one.y = i32(p + 24), one.shape = u32(p + 32);
            else one.width = i32(p + 4), one.height = i32(p + 8), one.x = i32(p + 12), one.y = i32(p + 16), one.shape = u32(p + 20);
            return one;
        };
        made.maskTop = shape(late ? 14 : 1), made.maskBottom = shape(late ? 15 : 5), made.pasteTop = shape(late ? 16 : 6), made.pasteBottom = shape(late ? 17 : 7);
        const std::size_t fixed = padFixed(), each = late ? 4 : 3;
        for (int i = 0; i < made.layers; ++i) made.reliefs.push_back(shape(fixed + static_cast<std::size_t>(i) * each)), made.pads.push_back(shape(fixed + static_cast<std::size_t>(i) * each + 2));
        return made;
    }

private:
    const std::string& m_bytes;
    std::unordered_map<std::uint32_t, std::string> m_strings;
    std::unordered_map<std::uint32_t, std::size_t> m_keys;
    std::vector<std::pair<std::string, int>> m_layouts[256];
    std::size_t m_words[256] = {};
    std::size_t m_xrefEnd = 0;
    std::uint32_t m_stringCount = 0;

    void need(std::size_t at, std::size_t size) const { if (at > m_bytes.size() || size > m_bytes.size() - at) damaged(); }
    std::uint32_t u32(std::size_t at) const {
        need(at, 4);
        const auto b = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<std::uint8_t>(m_bytes[at + i])); };
        return b(0) | (b(1) << 8) | (b(2) << 16) | (b(3) << 24);
    }
    std::int32_t i32(std::size_t at) const { return static_cast<std::int32_t>(u32(at)); }
    std::uint16_t u16(std::size_t at) const {
        need(at, 2);
        return static_cast<std::uint16_t>(static_cast<std::uint8_t>(m_bytes[at]) | (static_cast<std::uint8_t>(m_bytes[at + 1]) << 8));
    }
    std::string fixedText(std::size_t at, std::size_t size) const {
        need(at, size);
        const std::size_t end = m_bytes.find('\0', at);
        return m_bytes.substr(at, std::min(size, end == std::string::npos ? size : end - at));
    }
    static bool isText(int type) { return type == 0x68 || type == 0x6B || type == 0x6D || type == 0x6E || type == 0x6F || type == 0x71 || type == 0x73 || type == 0x78; }
    std::size_t defHead() const { return 28 + (version >= 172 ? 4u : 0u) + (version >= 174 ? 4u : 0u); }
    std::uint32_t defCount(const Thing& table) const { return u32(table.at + (version >= 172 ? 20 : 16)); }
    std::size_t defSize(int code) const {
        switch (code) {
            case 0x02: return 32 + 56 + (version >= 164 ? 12u : 0u) + (version >= 172 ? 8u : 0u);
            case 0x03: return (version >= 172 ? 64u : 32u) + (version >= 174 ? 4u : 0u);
            case 0x05: return 28 + (version >= 175 ? 4u : 0u);
            case 0x06: return 8 + (version < 172 ? 200u : 0u);
            case 0x08: return 32 + (version >= 174 && version < 190 ? 4u : 0u) + (version >= 172 ? 32u : 0u);
            case 0x0B: return 1016;
            case 0x0C: return 232;
            case 0x0D: return 200;
            case 0x0F: return 20;
            case 0x10: return 108 + (version >= 180 ? 4u : 0u);
            case 0x12: return 1052;
            default: damaged();
        }
    }
    std::size_t padFixed() const { return version < 165 ? 10 : version < 172 ? 11 : 21; }
    // The words of a padstack before its shapes.
    std::size_t padHead() const { return 16 + (version < 172 ? 68u + (version >= 165 ? 4u : 0u) : 176u + (version >= 180 ? 32u : 0u)); }
    int padLayers(const Thing& thing) const {
        const int count = u16(thing.at + 16 + (version < 172 ? 34 : 28));
        if (count > 256) damaged();
        return count;
    }

    // "name", "name*4" for four words, ">=172:name" and "<172:name" for some versions only.
    void layout(int kind, const char* words) {
        int place = 1;
        std::string all = std::string(words) + " ", one;
        for (const char c : all) {
            if (c != ' ') { one += c; continue; }
            if (one.empty()) continue;
            bool here = true;
            if (const std::size_t colon = one.find(':'); colon != std::string::npos) {
                here = one[0] == '<' ? version < std::stoi(one.substr(1)) : version >= std::stoi(one.substr(2));
                one = one.substr(colon + 1);
            }
            int count = 1;
            if (const std::size_t star = one.find('*'); star != std::string::npos) count = std::stoi(one.substr(star + 1)), one = one.substr(0, star);
            if (here) m_layouts[kind].push_back({one, place}), place += count;
            one.clear();
        }
        m_words[kind] = static_cast<std::size_t>(place);
    }
    void layouts() {
        layout(0x01, "key next parent u >=172:u width sx sy ex ey cx*2 cy*2 r*2 box*4");
        layout(0x04, "key next net item >=174:u");
        layout(0x05, "key next assign u*8 >=172:u*2 first field u");
        layout(0x06, "key next device symbol inst slot pin field >=172:u");
        layout(0x07, "key next >=172:u*3 part <172:u ref function field u pad");
        layout(0x08, ">=0:key >=172:u <172:string next >=172:string pinname >=172:field u");
        layout(0x09, "key u*4 >=172:u u*5 >=174:u");
        layout(0x0A, "key next u >=172:u u*13 >=174:u");
        layout(0x0C, "key next u*4 >=172:u*2 >=180:u x y w h u*3");
        if (version >= 174 && version < 180) ++m_words[0x0C];
        layout(0x0D, "key name next >=174:u x y stack u >=172:u flags rotation");
        layout(0x0E, "key next part u*3 >=172:u*2 box*4 field u*2 rotation");
        layout(0x0F, "key slot >=174:u <190:u*8 >=190:u next >=172:parent u*2");
        layout(0x10, "key >=172:next inst >=174:u u*5");
        layout(0x11, "key string next >=174:u u*2");
        layout(0x12, "key next u*3 >=165:u >=174:u");
        layout(0x14, "key next parent flags >=172:u first field u");
        for (const int kind : {0x15, 0x16, 0x17}) layout(kind, "key next parent flags >=172:u width sx sy ex ey");
        layout(0x1A, "key u*20");
        layout(0x1B, "key next name u >=172:u type assign rat field match model u*3");
        layout(0x1C, "key next name");
        layout(0x1D, "key next name field");
        layout(0x20, "key next first width gap u*3 angle >=174:u*10");
        layout(0x21, "size key");
        layout(0x22, "key >=172:u u*8");
        layout(0x23, "key next u*14 >=164:u*4 >=174:u");
        layout(0x24, "key next parent u >=172:u box*4 field match u rotation");
        layout(0x26, "key member >=172:u group field >=174:u");
        layout(0x28, "key next parent u >=172:flags >=172:u u*2 hole first hatch <172:flags field table >=172:u box*4");
        layout(0x29, "key u*4 x y stack u text u*2 rotation");
        layout(0x2B, "key name u*5 next inst u*3 field u*3 >=164:u >=172:u");
        layout(0x2C, "key next >=172:u*3 name <172:u array field u flags");
        layout(0x2D, "key next >=172:def <172:inst u >=172:u flags rotation x y >=172:inst graphics pads texts assembly areas u table");
        layout(0x2E, "key next u*6 >=172:u");
        layout(0x2F, "key u*6");
        layout(0x30, "key next >=172:u*2 >=172:font >=172:u >=174:u string >=172:group <172:u <172:font >=172:u x y u rotation <172:group >=181:u");
        layout(0x31, "key wrapper x y length");
        layout(0x32, "key next net flags >=172:u nextpad part track pad u*4 >=172:u text table box*4");
        layout(0x33, "key next net u >=172:u u >=172:part x y u stack field u*3 box*4");
        layout(0x34, "key next shape >=172:u flags first field u");
        layout(0x35, "next u*28 key");
        layout(0x36, "key next");
        layout(0x37, "key group next capacity count u >=174:u");
        layout(0x38, "key next list <166:u*5 >=166:u*2 u*7 >=174:u");
        layout(0x39, "key parent head u*11");
        layout(0x3A, "key next u >=174:u");
        layout(0x3C, "key >=174:u count");
        layout(0x3E, "key u*9");
        layout(0x03, "key next");
        layout(0x1E, "key next");
        layout(0x1F, "key next");
        layout(0x2A, "");
        layout(0x3B, "size");
        layout(0x27, "");
    }

    static std::size_t rounded(std::size_t size) { return (size + 3) / 4 * 4; }
    std::size_t sizeOf(const Thing& thing) const {
        const std::size_t at = thing.at, plain = m_words[thing.kind] * 4;
        switch (thing.kind) {
            case 0x03: {
                const std::size_t form = at + (version >= 172 ? 16 : 12), data = form + (version >= 172 ? 8 : 4);
                need(form, 4);
                const int type = static_cast<std::uint8_t>(m_bytes[form]);
                const std::size_t head = data - at, size = u16(form + 2);
                if (type == 0x65) return head;
                if (type == 0x64 || type == 0x66 || type == 0x67 || type == 0x6A) return head + 4;
                if (type == 0x69) return head + 8;
                if (isText(type)) return head + rounded(size);
                if (type == 0x6C) return head + 4 + 4 * static_cast<std::size_t>(u32(data));
                if (type == 0x70 || type == 0x74) return head + rounded(4 + u16(data + 2) + 4 * static_cast<std::size_t>(u16(data)));
                if (type == 0xF6) return head + 80;
                if (size == 4 || size == 8) return head + size;
                damaged();
            }
            case 0x1C: {
                const bool late = version >= 172;
                const std::size_t shapes = padFixed() + static_cast<std::size_t>(padLayers(thing)) * (late ? 4 : 3);
                need(at, 4);
                const std::size_t more = static_cast<std::uint8_t>(m_bytes[at + 2]);
                return padHead() + shapes * (late ? 36 : 28) - (late ? 0 : 4) + more * (late ? 40 : 32);
            }
            case 0x1D: return 24 + u16(at + 22) * static_cast<std::size_t>(version == 161 ? 48 : 56) + u16(at + 20) * static_cast<std::size_t>(256) + (version >= 172 ? 4 : 0);
            case 0x1E: {
                const std::size_t head = 12 + (version >= 161 ? 4u : 0u) + 8;
                return head + (version >= 172 ? 4 : 0) + rounded(u32(at + head - 4));
            }
            case 0x1F: {
                const std::size_t count = u16(at + 26);
                return 28 + (version >= 175 ? count * 384 + 8 : version >= 172 ? count * 280 + 8 : version >= 162 ? count * 280 + 4 : count * 240 + 4);
            }
            case 0x21: {
                const std::size_t size = u32(at + 4);
                if (size < 12) damaged();
                return size;
            }
            case 0x27: {
                const std::size_t end = m_xrefEnd == 0 ? m_bytes.size() : m_xrefEnd - 1;
                if (end <= at || end > m_bytes.size()) damaged();
                return end - at;
            }
            case 0x2A: return 4 + (version >= 174 ? 4 : 0) + u16(at + 2) * static_cast<std::size_t>(version >= 165 ? 12 : 36) + 4;
            case 0x31: return (version >= 174 ? 28 : 24) + rounded(u16(at + 22));
            case 0x36: {
                const std::size_t count = u32(at + (version >= 172 ? 16 : 12));
                if (count > 1'000'000 || defCount(thing) > count) damaged();
                return defHead() + count * defSize(u16(at + 2));
            }
            case 0x37: {
                if (word(thing, "count") > word(thing, "capacity")) damaged();
                return plain + 4 * static_cast<std::size_t>(word(thing, "capacity"));
            }
            case 0x3B: return 8 + 160 + (version >= 172 ? 12 : 8) + rounded(u32(at + 4));
            case 0x3C: return plain + 4 * static_cast<std::size_t>(word(thing, "count"));
            default: return plain;
        }
    }

    void readHead() {
        const bool late = version >= 180;
        std::size_t at = 32;
        if (late) m_xrefEnd = u32(at + 8), m_stringCount = u32(at + 20), at += 64;
        else at += 28;
        for (int i = 0; i < (late ? 24 : 23); ++i, at += 8) lists[i] = {u32(at), u32(at + 4)};
        at += 4 + (version >= 181 ? 32 : 0) + 60 + 8 + (late ? 36 : 68);
        units = static_cast<std::uint8_t>(m_bytes[at]);
        at += 8;
        if (!late) m_xrefEnd = u32(at + 4), at += 8;
        at += 4;
        if (!late) m_stringCount = u32(at), at += 4;
        at += 200 + 12;
        divisor = u32(at);
        at += 4 + 4 * static_cast<std::size_t>(version >= 181 ? 102 : 110);
        for (std::uint32_t& list : layerMap) list = u32(at + 4), at += 8;
        if (units < 1 || units > 5 || divisor == 0) damaged();
    }

    std::size_t m_first = 0;
    void readStrings() {
        std::size_t at = 0x1200;
        for (std::uint32_t i = 0; i < m_stringCount; ++i) {
            const std::uint32_t id = u32(at);
            const std::size_t end = m_bytes.find('\0', at + 4);
            if (end == std::string::npos) damaged();
            m_strings[id] = m_bytes.substr(at + 4, end - at - 4);
            at = rounded(end + 1);
        }
        m_first = at;
    }
    void readThings() {
        for (std::size_t at = m_first; at < m_bytes.size();) {
            Thing thing;
            thing.kind = static_cast<std::uint8_t>(m_bytes[at]), thing.at = at;
            if (thing.kind == 0) {   // then only zeros up to the end
                if (m_bytes.find_first_not_of('\0', at) != std::string::npos) damaged();
                break;
            }
            if (m_words[thing.kind] == 0) damaged();
            const std::size_t size = sizeOf(thing);
            need(at, size);
            if (thing.kind == 0x2A) m_keys[u32(at + size - 4)] = things.size();
            else if (thing.kind != 0x27 && thing.kind != 0x3B) m_keys[word(thing, "key")] = things.size();
            things.push_back(thing);
            at += size;
        }
    }
};

}  // namespace ctrleda::io::allegro
