// A small board as Allegro saves it, made in the tests themselves.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace allegro_sample {

// A file as Allegro 17.2 writes it, put together word by word: 4 copper layers, in mils with two decimals.
class AllegroBytes {
public:
    std::string bytes = std::string(0x1200, '\0');
    std::uint32_t next = 0x1000;
    std::map<std::string, std::uint32_t> strings;
    std::string names, things;

    static void put(std::string& into, std::size_t at, std::uint32_t value, int size = 4) {
        for (int i = 0; i < size; ++i) into[at + static_cast<std::size_t>(i)] = static_cast<char>((value >> (8 * i)) & 0xFF);
    }
    std::uint32_t text(const std::string& words) {
        const auto known = strings.find(words);
        if (known != strings.end()) return known->second;
        const std::uint32_t id = 0x04000000u + static_cast<std::uint32_t>(strings.size()) + 1;
        std::string one(4, '\0');
        put(one, 0, id);
        one += words + '\0';
        while (one.size() % 4 != 0) one += '\0';
        names += one;
        return strings[words] = id;
    }
    // A thing of so many words, some of them given by their place.
    void thing(int kind, std::size_t words, const std::map<int, std::uint32_t>& set, int group = 0, int layer = 0) {
        std::string one(words * 4, '\0');
        one[0] = static_cast<char>(kind), one[2] = static_cast<char>(group), one[3] = static_cast<char>(layer);
        for (const auto& [place, value] : set) put(one, static_cast<std::size_t>(place) * 4, value);
        things += one;
    }
    std::uint32_t key() { return next += 16; }
    // Lines from corner to corner; gives the first of them. `after`: what the last one names as the next, its owner.
    std::uint32_t run(const std::vector<std::pair<int, int>>& corners, std::uint32_t owner, int width = 0) {
        const std::uint32_t first = next + 16;
        for (std::size_t i = 0; i + 1 < corners.size(); ++i) {
            const std::uint32_t me = key();
            const auto [ax, ay] = corners[i];
            const auto [bx, by] = corners[i + 1];
            thing(0x15, 11, {{1, me}, {2, i + 2 < corners.size() ? me + 16 : owner}, {3, owner}, {6, static_cast<std::uint32_t>(width)}, {7, static_cast<std::uint32_t>(ax)}, {8, static_cast<std::uint32_t>(ay)}, {9, static_cast<std::uint32_t>(bx)}, {10, static_cast<std::uint32_t>(by)}});
        }
        return first;
    }
    void list(int which, std::uint32_t head) { put(bytes, 60 + static_cast<std::size_t>(which) * 8 + 4, head); }

    std::string whole() {
        std::string all = bytes + names + things;
        put(all, 0, 0x00140400), put(all, 404, static_cast<std::uint32_t>(strings.size()));
        put(all, 384, 1, 1), put(all, 620, 100);
        put(all, 32, static_cast<std::uint32_t>(all.size()));
        return all;
    }
};

// GND: two through vias, joined on the top, the first in a pour on the second layer. SIG: a track on the third layer
// that goes by the first via, close to its hole.
inline std::string smallBoard() {
    AllegroBytes f;
    const std::uint32_t layers = f.key();
    std::string copper(4, '\0');
    copper[0] = 0x2A, copper[2] = 4;
    for (const char* name : {"TOP", "GND", "SIG", "BOTTOM"}) {
        std::string one(12, '\0');
        AllegroBytes::put(one, 0, f.text(name));
        copper += one;
    }
    copper += std::string(4, '\0');
    AllegroBytes::put(copper, copper.size() - 4, layers);
    f.things += copper;
    AllegroBytes::put(f.bytes, 1064 + 6 * 8 + 4, layers);

    // The padstack of the vias: 24 mils, a hole of 12, no pad on inner layers nothing comes to.
    const std::uint32_t stack = f.key();
    std::string pad(192 + (21 + 4 * 4) * 36, '\0');
    pad[0] = 0x1C;
    AllegroBytes::put(pad, 4, stack), AllegroBytes::put(pad, 12, f.text("VIA24"));
    pad[16 + 14] = 0x21, pad[16 + 28] = 4;
    AllegroBytes::put(pad, 16 + 48, 1200);
    for (int layer = 0; layer < 4; ++layer) {
        const std::size_t p = 192 + (21 + static_cast<std::size_t>(layer) * 4 + 2) * 36;
        pad[p] = 0x02;
        AllegroBytes::put(pad, p + 8, 2400), AllegroBytes::put(pad, p + 12, 2400);
    }
    f.things += pad;

    const std::uint32_t gnd = f.key(), sig = f.key(), ofGnd = f.key(), ofSig = f.key();
    f.thing(0x1B, 15, {{1, gnd}, {2, sig}, {3, f.text("GND")}, {7, ofGnd}});
    f.thing(0x1B, 15, {{1, sig}, {3, f.text("SIG")}, {7, ofSig}});
    f.list(5, gnd);
    const std::uint32_t one = f.key(), two = f.key(), top = f.key(), inner = f.key();
    f.thing(0x04, 5, {{1, ofGnd}, {2, gnd}, {3, gnd}, {4, one}});
    f.thing(0x04, 5, {{1, ofSig}, {2, sig}, {3, sig}, {4, inner}});
    f.thing(0x33, 20, {{1, one}, {2, two}, {3, ofGnd}, {8, 40000}, {9, 40000}, {11, stack}});
    f.thing(0x33, 20, {{1, two}, {2, top}, {3, ofGnd}, {8, 80000}, {9, 40000}, {11, stack}});
    const std::uint32_t line = f.run({{40000, 40000}, {80000, 40000}}, top, 1000);
    f.thing(0x05, 17, {{1, top}, {2, ofGnd}, {3, ofGnd}, {14, line}}, 0x06, 0);
    // 18 mils beside the middle of the first via: its hole ends at 6, its pad would at 12.
    const std::uint32_t way = f.run({{41800, 20000}, {41800, 60000}}, inner, 600);
    f.thing(0x05, 17, {{1, inner}, {2, ofSig}, {3, ofSig}, {14, way}}, 0x06, 2);

    // The outline and the pour, whose net a table names over an array.
    const std::uint32_t edge = f.key(), pour = f.key(), table = f.key(), array = f.key();
    const std::uint32_t round = f.run({{0, 0}, {120000, 0}, {120000, 80000}, {0, 80000}, {0, 0}}, edge);
    f.thing(0x28, 19, {{1, edge}, {2, pour}, {10, round}}, 0x01, 0xFD);
    const std::uint32_t area = f.run({{20000, 20000}, {60000, 20000}, {60000, 60000}, {20000, 60000}, {20000, 20000}}, pour);
    f.thing(0x28, 19, {{1, pour}, {10, area}, {13, table}}, 0x15, 1);
    f.thing(0x2C, 11, {{1, table}, {7, array}});
    f.thing(0x37, 8, {{1, array}, {2, table}, {4, 1}, {5, 1}, {7, gnd}});
    f.list(3, edge);
    return f.whole();
}

}  // namespace allegro_sample
