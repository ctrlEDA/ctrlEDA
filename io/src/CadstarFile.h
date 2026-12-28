// The archives of CADSTAR (.cpa, .csa): lists in round brackets, a name first, then words, texts in quotes and further
// lists in any order. Lengths are hundredths of a micrometre, angles thousandths of a degree counter-clockwise, Y goes up.
//
// What the lists mean is known from the importer of KiCad (GPL v3, by its authors).
#pragma once

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ctrleda/core/Geometry.h"
#include "ctrleda/core/Schematic.h"
#include "TextBoard.h"

namespace ctrleda::io::cadstar {

using core::Coord;
using core::Point;

struct Node {
    std::string name;
    std::vector<std::string> words;
    std::vector<Node> inside;

    const Node* child(const char* called) const {
        for (const Node& one : inside) if (one.name == called) return &one;
        return nullptr;
    }
    bool has(const char* called) const { return child(called) != nullptr; }
    std::string word(std::size_t i = 0) const { return i < words.size() ? words[i] : std::string(); }
    std::string of(const char* called, std::size_t i = 0) const { const Node* one = child(called); return one ? one->word(i) : std::string(); }
    double number(std::size_t i = 0, double otherwise = 0) const {
        if (i >= words.size()) return otherwise;
        char* end = nullptr;
        const double value = std::strtod(words[i].c_str(), &end);
        return end != words[i].c_str() && std::abs(value) < 1e12 ? value : otherwise;
    }
    Coord length(std::size_t i = 0, Coord otherwise = 0) const { return i < words.size() ? static_cast<Coord>(std::llround(number(i) * 10)) : otherwise; }
    Coord lengthOf(const char* called, Coord otherwise = 0) const { const Node* one = child(called); return one ? one->length(0, otherwise) : otherwise; }
    double angle(const char* called = "ORIENT") const { const Node* one = child(called); return one ? std::fmod(one->number() / 1000 + 360'000, 360) : 0; }
    Point point() const { return {length(0), length(1)}; }
    Point place() const { const Node* one = child("PT"); return one ? one->point() : Point{}; }
};

inline Node parse(const std::string& text) {
    const auto damaged = [] { return std::runtime_error("The archive of CADSTAR cannot be read: the file is damaged"); };
    std::vector<Node> stack(1);
    bool named = true;   // the word that comes is the name of the list
    for (std::size_t i = text.find('('); i < text.size();) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c)) || c == '\0' || c == 0x1A) { ++i; continue; }
        if (c == '(') {
            if (stack.size() > 60) throw damaged();
            stack.push_back({}), named = false, ++i;
            continue;
        }
        if (c == ')') {
            if (stack.size() < 2) throw damaged();
            Node made = std::move(stack.back());
            stack.pop_back();
            stack.back().inside.push_back(std::move(made));
            named = true, ++i;
            continue;
        }
        std::string word;
        if (c == '"') {
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    ++i;
                    word += text[i] == 'n' ? '\n' : text[i] == 't' ? '\t' : text[i];
                    if (text[i] == 'r') word.pop_back();
                } else if (text[i] != '\r') {
                    word += text[i];
                }
            }
            ++i;
        } else {
            while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '(' && text[i] != ')') word += text[i++];
        }
        if (!named) stack.back().name = word, named = true;
        else stack.back().words.push_back(asUtf8(word));
    }
    if (stack.size() != 1) throw damaged();
    return std::move(stack.back());
}

// The whole archive: its one list, of which `name` is wanted.
inline Node archive(const std::string& text, const char* name) {
    Node all = parse(text);
    for (Node& one : all.inside) {
        if (one.name != name) continue;
        const Node* head = one.child("HEADER");
        const Node* resolution = head ? head->child("RESOLUTION") : nullptr;
        const Node* metric = resolution ? resolution->child("METRIC") : nullptr;
        if (resolution && (!metric || metric->word(0) != "HUNDREDTH" || metric->word(1) != "MICRON")) throw std::runtime_error("The archive of CADSTAR uses a unit of length that is not known");
        return std::move(one);
    }
    throw std::runtime_error("This is no archive of CADSTAR");
}

// The things of a list by the first word they carry.
inline std::map<std::string, const Node*> byName(const Node* list, const char* kind) {
    std::map<std::string, const Node*> made;
    if (list) for (const Node& one : list->inside) if (one.name == kind) made[one.word()] = &one;
    return made;
}

// ---- lines ----

struct Piece {   // of a line: straight, or round `centre` by `sweep` degrees
    Point a, b, centre;
    double sweep = 0;
    Point middle() const {
        if (sweep == 0) return {(a.x + b.x) / 2, (a.y + b.y) / 2};
        return core::Point(TextBoard::arc(a, centre, sweep / 2).back());
    }
    Coord bow() const { return sweep == 0 ? 0 : core::arcBow(a, b, middle()); }
};
inline bool isVertex(const Node& one) { return one.name == "PT" || one.name == "ACWARC" || one.name == "CWARC" || one.name == "ACWSEMI" || one.name == "CWSEMI"; }
// The piece from `from` to such a corner.
inline Piece pieceTo(Point from, const Node& to) {
    Piece made;
    made.a = from;
    if (to.name == "PT") {
        made.b = to.point();
        return made;
    }
    std::vector<Point> at;
    for (const Node& one : to.inside) if (one.name == "PT") at.push_back(one.point());
    const bool half = to.name == "ACWSEMI" || to.name == "CWSEMI", left = to.name[0] == 'A';
    made.b = at.empty() ? from : at.back();
    if (at.size() < (half ? 1u : 2u) || made.a == made.b) return made;
    made.centre = half ? Point{(made.a.x + made.b.x) / 2, (made.a.y + made.b.y) / 2} : at.front();
    const auto way = [&](Point p) { return std::atan2(static_cast<double>(p.y - made.centre.y), static_cast<double>(p.x - made.centre.x)) * 180 / 3.14159265358979323846; };
    double sweep = half ? 180 : std::fmod(way(made.b) - way(made.a) + 720, 360);
    made.sweep = left ? sweep : half ? -180 : sweep - 360;
    return made;
}
inline std::vector<Piece> piecesOf(const Node& shape) {
    std::vector<Piece> made;
    bool first = true;
    Point last;
    for (const Node& one : shape.inside) {
        if (!isVertex(one)) continue;
        if (first) { last = one.name == "PT" ? one.point() : Point{}, first = false; continue; }
        made.push_back(pieceTo(last, one));
        last = made.back().b;
    }
    return made;
}
inline std::vector<Point> runOf(const std::vector<Piece>& pieces) {
    std::vector<Point> run;
    for (const Piece& one : pieces) {
        if (run.empty()) run.push_back(one.a);
        if (one.sweep == 0) { if (run.back() != one.b) run.push_back(one.b); continue; }
        const std::vector<Point> round = TextBoard::arc(one.a, one.centre, one.sweep, &one.b);
        run.insert(run.end(), round.begin() + 1, round.end());
    }
    return run;
}
inline std::vector<Point> ringOf(const Node& shape) {
    std::vector<Point> ring = runOf(piecesOf(shape));
    while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
    return ring;
}
inline const Node* shapeIn(const Node& thing) {
    for (const Node& one : thing.inside) if (one.name == "OPENSHAPE" || one.name == "OUTLINE" || one.name == "SOLID" || one.name == "HATCHED") return &one;
    return nullptr;
}
inline std::vector<std::vector<Point>> cutoutsOf(const Node& shape) {
    std::vector<std::vector<Point>> made;
    for (const Node& one : shape.inside) if (one.name == "CUTOUT") if (std::vector<Point> ring = ringOf(one); ring.size() >= 3) made.push_back(std::move(ring));
    return made;
}

// A symbol put on a sheet or a board: mirrored about its origin, made larger, turned, moved.
struct Placed {
    Point origin, at;
    double scale = 1, turn = 0;
    bool mirror = false;

    Point operator()(Point p) const {
        double x = static_cast<double>(p.x - origin.x) * (mirror ? -scale : scale), y = static_cast<double>(p.y - origin.y) * scale;
        const double t = turn * 3.14159265358979323846 / 180, c = std::cos(t), s = std::sin(t);
        return {at.x + static_cast<Coord>(std::llround(x * c - y * s)), at.y + static_cast<Coord>(std::llround(x * s + y * c))};
    }
    Piece operator()(Piece p) const {
        p.a = (*this)(p.a), p.b = (*this)(p.b), p.centre = (*this)(p.centre);
        if (mirror) p.sweep = -p.sweep;
        return p;
    }
};
inline Placed placedAs(const Node& thing, Point origin) {
    Placed made;
    made.origin = origin, made.at = thing.place(), made.turn = thing.angle(), made.mirror = thing.has("MIRROR");
    if (const Node* scale = thing.child("SCALE"); scale && scale->number(0) > 0 && scale->number(1) > 0) made.scale = std::clamp(scale->number(0) / scale->number(1), 0.001, 1000.0);
    return made;
}

// ---- words ----

// "<@REG_USER Smith@>" is a field with what it said when the file was written.
inline std::string withoutFields(const std::string& text) {
    static const char* const kinds[] = {"DESIGN TITLE", "SHORT_JOBNAME", "LONG_JOBNAME", "NUM_OF_SHEETS", "SHEET_NUMBER", "SHEET_NAME", "VARIANT_NAME", "VARIANT_DESCRIPTION", "REG_USER", "COMPANY_NAME", "CURRENT_USER",
                                        "DATE", "TIME", "MACHINE_NAME", "FROM_FILE", "DISTANCE", "UNITS SHORT", "UNITS ABBREV", "UNITS FULL", "HYPERLINK"};
    std::string made;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t from = text.find("<@", i), to = from == std::string::npos ? from : text.find("@>", from);
        const char* kind = nullptr;
        if (to != std::string::npos) for (const char* one : kinds) if (text.compare(from + 2, std::string(one).size(), one) == 0) { kind = one; break; }
        if (!kind) {
            if (from == std::string::npos) return made + text.substr(i);
            made += text.substr(i, from + 2 - i), i = from + 2;
            continue;
        }
        std::string value = text.substr(from + 2 + std::string(kind).size(), to - from - 2 - std::string(kind).size());
        if (!value.empty() && value[0] == '"') if (const std::size_t end = value.find('"', 1); end != std::string::npos) value = value.substr(end + 1);
        if (!value.empty() && value[0] == ' ') value.erase(0, 1);
        made += text.substr(i, from - i) + value, i = to + 2;
    }
    return made;
}
// 'RESET' has a line over it.
inline std::string withBars(const std::string& name) {
    std::string made;
    bool open = false;
    for (const char c : name) {
        if (c != '\'') { made += c; continue; }
        made += open ? "}" : "~{", open = !open;
    }
    return open ? made + "}" : made;
}
// How a text stands against its place: across -1 it begins there, 0, 1; up -1 it stands on it, 0, 1 it hangs under it.
inline std::pair<int, int> alignOf(const Node& text) {
    const std::string how = text.of("ALIGN");
    const auto ends = [&](const char* with) { const std::string end = with; return how.size() >= end.size() && how.compare(how.size() - end.size(), end.size(), end) == 0; };
    return {ends("RIGHT") ? 1 : !how.empty() && ends("CENTER") ? 0 : -1, how.rfind("TOP", 0) == 0 ? 1 : how.rfind("CENTER", 0) == 0 ? 0 : -1};
}

// The parts of the library: which pin of the part a pad of the footprint or a terminal of a gate is.
struct Parts {
    std::map<std::string, const Node*> all;
    std::map<std::string, std::string> attributes;   // the names of the attributes, by their number

    void read(const Node& top) {
        all = byName(top.child("PARTS"), "PART");
        const Node* assigned = top.child("ASSIGNMENTS");
        for (const auto& [id, one] : byName(assigned ? assigned->child("CODEDEFS") : nullptr, "ATTRNAME")) attributes[id] = one->word(1);
    }
    const Node* definition(const std::string& id) const { const auto found = all.find(id); return found == all.end() ? nullptr : found->second->child("PARTDEFINITION"); }
    std::string nameOf(const std::string& id) const { const auto found = all.find(id); return found == all.end() ? std::string() : found->second->word(1); }
    // Everything said of the part, and of the thing `own` made from it.
    std::map<std::string, std::string> fields(const std::string& id, const Node* own) const {
        std::map<std::string, std::string> made;
        const auto take = [&](const Node* from) {
            if (from) for (const Node& one : from->inside) if (one.name == "ATTR") if (const auto known = attributes.find(one.word()); known != attributes.end() && !one.word(1).empty()) made[known->second] = one.word(1);
        };
        const auto found = all.find(id);
        take(definition(id)), take(found == all.end() ? nullptr : found->second), take(own);
        return made;
    }
    static std::string numberOf(const Node& pin) {
        const std::string name = pin.of("PINNAME"), identifier = pin.of("PINIDENTIFIER");
        return !name.empty() ? name : !identifier.empty() ? identifier : pin.word();
    }
};
// The fields a person gave, without those of the program itself, which stand in brackets; the value goes to `value`.
inline std::map<std::string, std::string> ownFields(const std::map<std::string, std::string>& all, std::string& value) {
    std::map<std::string, std::string> made;
    for (const auto& [name, text] : all) {
        if (name == "Value") value = text;
        else if (name.empty() || name[0] != '(') made[name] = text;
    }
    return made;
}
inline std::string joinedName(const std::string& name, const std::string& alternate) { return alternate.empty() ? name : name + " (" + alternate + ")"; }

}  // namespace ctrleda::io::cadstar
