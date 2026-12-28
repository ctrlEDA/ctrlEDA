// Small files of DipTrace written by the tests themselves, record by record as the importer reads them.
#pragma once

#include <initializer_list>
#include <string>
#include <vector>

namespace diptrace_sample {

class Writer {
public:
    Writer(const std::string& magic, int version, int wide) : m_wide(version >= wide) {
        bytes = static_cast<char>(magic.size()) + magic;
        whole(version);
    }
    std::string bytes;

    void whole(int value) {
        const unsigned raw = static_cast<unsigned>(value + 1'000'000);
        for (const int shift : {16, 8, 0}) bytes += static_cast<char>(raw >> shift);
    }
    void length(int value) {
        const unsigned raw = static_cast<unsigned>(value + 1'000'000'000);
        for (const int shift : {24, 16, 8, 0}) bytes += static_cast<char>(raw >> shift);
    }
    void text(const std::string& value) {   // letters below 256 only
        if (!m_wide) {
            whole(static_cast<int>(value.size())), bytes += value;
            return;
        }
        bytes += static_cast<char>(value.size() >> 8), bytes += static_cast<char>(value.size());
        for (const char one : value) bytes += '\0', bytes += one;
    }
    // One value after the other: b a byte, i a whole number, L a length, s a text. What is not given is zero or empty.
    void put(const char* kinds, std::initializer_list<int> numbers = {}, std::initializer_list<std::string> texts = {}) {
        auto number = numbers.begin();
        auto words = texts.begin();
        for (const char* kind = kinds; *kind; ++kind) {
            if (*kind == 's') {
                text(words != texts.end() ? *words++ : std::string());
                continue;
            }
            const int value = number != numbers.end() ? *number++ : 0;
            if (*kind == 'b') bytes += static_cast<char>(value);
            else if (*kind == 'i') whole(value);
            else length(value);
        }
    }

private:
    bool m_wide;
};

inline int mm(double value) { return static_cast<int>(value * 30000); }

inline void titles(Writer& to) {
    to.put("sLLii", {0, 0, 1, 1}), to.put("LLibbbb"), to.whole(1), to.put("biiibbbssLLLLbLL", {}, {"Title", "Arial"});
    for (int i = 0; i < 5; ++i) to.put("sLLiii");
}
inline void model(Writer& to) { to.put("sLLLLLLLLLbb"); }

// 20 x 10 mm, two layers: R1 in front, C1 (0.5 x 0.5 mm smaller, turned) behind, a track that changes the layer, a pour of
// GND behind, a text on the silkscreen.
inline std::string board(int version = 41) {
    Writer to("DTBOARD", version, 38);
    to.put("Lii"), version > 37 ? to.put("s") : to.put("i"), to.put("bLLLL");
    to.whole(4);
    for (const auto& [x, y] : {std::pair{0, 0}, {20, 0}, {20, 10}, {0, 10}}) to.put("LLb", {mm(x), mm(y)});
    to.put("biiLLbLLLLbbb");
    to.whole(2);
    for (const char* name : {"Top", "Bottom"}) to.put("bibbbsiiiLb", {0, 0, 0, 0, 0, 0, 0, -1}, {name});
    to.put("iiiiiisLLbLLbbbbbssb");
    to.whole(0), to.whole(0), to.whole(1), to.put("sbLLii", {0, 0, 0, 0, 1}, {"Default"});
    to.whole(1), to.put("sibbbb", {}, {"Default"}), to.whole(1);
    for (int i = 0; i < 25; ++i) to.length(i == 0 ? mm(0.25) : i == 3 ? mm(0.2) : 0);
    to.put("LLi", {0, 0, 2}), to.whole(0), to.whole(1), to.put("bbbbiiLLLii");
    to.put("bi");

    to.whole(2);
    for (int part = 0; part < 2; ++part) {
        const bool back = part == 1;
        to.put("bbiiiiii", {0, 0, 0, 0, 0, back ? 1 : 0, 0, part});
        to.put("ibiiiiLLLLbib", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, back ? 1 : 0, 0, back ? 1 : 0});
        to.put("iLLbb");
        to.whole(1), to.put("ssi", {}, {"Maker", "Yageo"});
        to.put("iiLbsii", {}, {"library"});
        to.put("bbbbLLLLbLbbii", {0, 0, 0, 0, back ? mm(15) : mm(5), mm(5)});
        to.put("sLLLLLLii", {mm(back ? 2 : 4), mm(back ? 4 : 2)}, {back ? "CAP" : "RES-0805"});
        to.put("ssss", {}, {back ? "CAP" : "RES", back ? "C1" : "R1", back ? "100n" : "10k", ""});
        to.whole(4);
        for (int i = 0; i < 4; ++i) {
            const int pad = i == 1 ? 0 : 1;
            to.put("biiLLss", {0, i, pad, mm(pad ? 1.5 : -1.5), 0}, {std::to_string(pad + 1), ""});
            to.put("LLLLibibi", {mm(1), mm(1.2), back ? mm(0.6) : 0, back ? mm(0.6) : 0, 0, back ? 0 : 1, 2, 0, 0});
            to.put("biiibbbbbLLb");
        }
        to.whole(1);
        to.put("iLLLLLLbissbiLLiiLi", {1, -5000, -5000, 5000, -5000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, mm(0.15)});
        to.whole(3);
        for (int i = 0; i < 3; ++i) to.put("bLLLLb", {0, 0, mm(3), mm(1), i == 1 ? mm(0.8) : 0});
        to.whole(0), model(to);
    }
    to.whole(0);
    to.whole(2);
    for (int net = 0; net < 2; ++net) {
        to.put("bbiiiiiLLsLLbbbbbbbbi", {0, 0, 0, 0, 0, net}, {net ? "GND" : ""});
        to.whole(1), to.put("ii");
        to.whole(net ? 0 : 2);
        for (int chain = 0; chain < (net ? 0 : 2); ++chain) {
            to.put("iiiiiibbbbbii"), to.whole(2);
            for (int k = 0; k < 2; ++k) {
                const bool via = chain != k;
                to.put("LLiiLLbib", {chain == 0 ? (k ? mm(8) : mm(3.5)) : (k ? mm(13.5) : mm(8)), mm(5), chain, 0, mm(0.3), via ? mm(0.8) : 0});
                to.put("iLiib", {via ? 0 : -1, via ? mm(0.4) : 0});
            }
        }
    }
    to.whole(1);
    to.put("bbibiiiiiibbbbbbbbbLiLLLLs", {0, 0, 1, 0, 1, 0, 6, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, mm(4), mm(1), mm(8), mm(2)}, {"REV A"});
    to.put("sbibLLib");
    to.whole(0);
    to.put("LLLLLL"), titles(to), to.put("biiisibLLLi");
    to.whole(1);
    to.put("bbbLLLiiii", {0, 0, 0, 0, mm(0.3), 0, 0, 1, 1, 4});
    for (const auto& [x, y] : {std::pair{1, 1}, {19, 1}, {19, 9}, {1, 9}}) to.put("LL", {mm(x), mm(y)});
    to.whole(0), to.whole(0);
    to.put("iiLL", {0, 1, mm(0.3), mm(0.4)}), to.whole(0), to.put("bbbbLbbbibbiLbbi");
    return to.bytes;
}

struct SamplePin {
    int side, net, x, y;   // in tenths of a millimetre
    const char* name;
    const char* number;
};

// Two sheets. On the first R1 from the net SIG to a port of GND and pin 1 of U1; on the second pin 2 of U1, by the name of
// the net alone, and pin 3 that nothing is at.
inline std::string schematic(int version = 38) {
    Writer to("DTSCHEM", version, 34);
    to.put("Liii");
    to.whole(2), to.put("sisi", {}, {"Main", "Second"});
    to.put("iiiiibLLssbLL"), to.whole(0), to.put("LLi");
    struct SamplePart {
        int sheet, x;
        bool port;
        const char *name, *reference, *value, *unit;
        std::vector<SamplePin> pins;
    };
    const std::vector<SamplePart> parts = {
        {0, 500, false, "RES", "R1", "10k", "Part 1", {{0, 0, -25, 0, "1", "1"}, {2, 1, 25, 0, "2", "2"}}},
        {0, 700, true, "GND", "NetPort1", "", "Part 1", {{0, 1, 25, 0, "GND", "1"}}},
        {0, 300, false, "CHIP", "U1", "", "Part 1", {{2, 0, 50, 0, "~RST~", "1"}}},
        {1, 300, false, "CHIP", "U1", "", "Part 2", {{0, 0, -50, 0, "IN", "2"}, {0, -1, -50, 25, "NC", "3"}}},
    };
    to.whole(static_cast<int>(parts.size()));
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const SamplePart& part = parts[i];
        to.put("bbiiiiiiiLLLL", {1, 0, 0, 0, 0, part.sheet, 0, -1, static_cast<int>(i), part.x * 3000, 300 * 3000, mm(5), mm(5)});
        to.put("sssss", {}, {part.name, part.reference, part.value, part.port ? "P" : "R", part.name});
        to.put("iibiissbiiiLLLLsi", {part.port ? 5 : 0}, {part.unit, "1", ""});
        to.whole(1), to.put("ssi", {}, {"Maker", "Yageo"});
        to.put("iibLsi"), to.whole(1), to.put("s", {}, {"R1 1 2 10k"});
        to.put("ssbb", {}, {"", "https://example.com/data.pdf"});
        to.whole(static_cast<int>(part.pins.size()));
        for (const SamplePin& pin : part.pins) to.put("biiiiLLLssbbLLLLibbsbiLL", {0, 0, pin.side, 0, pin.net, pin.x * 3000, pin.y * 3000, mm(2.5), 0, part.name == std::string("CHIP") ? 1 : 0, 0, 0, 0, 0, 2}, {pin.name, pin.number});
        to.whole(2);
        to.put("biiibbbissLiLLLLbbLL", {0, 0, 4, 0, 0, 0, 0, 0, 7500, 2, mm(-2.5), mm(-1), mm(2.5), mm(1)});
        to.put("biiibbbissLiLLLLLLbbLL", {0, 0, 2, 0, 0, 0, 0, 0, 7500, 3, mm(-1), 0, 0, mm(-1), mm(1), 0});
        to.whole(0), to.put("ibbbbiiLLbLbiLLLLibLLi");
        to.put("sLLLLb", {}, {part.port ? "" : "RES-0805"}), to.whole(0), to.whole(0);
        to.whole(1), to.put("biLLssLLLLibib", {}, {"1", ""}), to.whole(0), to.put("bbbbbbLL");
        to.whole(1), to.put("iLLLLLLbissbiLLiiLi");
        to.whole(1), to.put("bLLLLb"), to.whole(0), model(to);
    }
    to.whole(1), to.put("bbbLLiiiiisb");
    to.whole(2);
    to.put("bbiiibbbbbbbbbiiiLssiiLLLLiibbLL", {0, 0, 0, 10, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7500, 0, 2, mm(40), mm(40), mm(50), mm(42)}, {"Arial", "Hello"});
    to.put("bbiiibbbbbbbbbiiiLssiiLLLLiibbLL", {0, 0, 0, 1, 0, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 1, 0, 7500, 0, 2, mm(40), mm(40), mm(50), mm(40)});
    to.whole(2);
    const auto wire = [&](std::initializer_list<int> xs) {
        to.put("iiiiiiiiiiiib"), to.whole(static_cast<int>(xs.size()));
        for (const int x : xs) to.put("LLi", {x, 300 * 3000});
        to.put("bibi");
    };
    to.put("bbbbiiiisLLib", {}, {"SIG"}), to.whole(3), to.put("iiiiii", {0, 0, 2, 0, 3, 0}), to.whole(1), wire({mm(37.5), mm(45)}), to.put("bbbbb");
    // The wire ends a hair beside the port.
    to.put("bbbbiiiisLLib", {0, 0, 0, 0, 0, 0, 1}, {""}), to.whole(2), to.put("iiii", {0, 1, 1, 0}), to.whole(1), wire({mm(55), mm(60), mm(70) + 200}), to.put("bbbbb");
    to.whole(1), to.put("bbiiiiis", {}, {"D"}), to.whole(0), to.whole(1);
    to.put("iiiiiiiiiiii"), to.whole(2), to.put("LLiLLi", {mm(10), mm(60), 0, mm(20), mm(60)}), to.put("bi"), to.put("b"), to.whole(0);
    to.whole(0), to.whole(0);
    return to.bytes;
}

}  // namespace diptrace_sample
