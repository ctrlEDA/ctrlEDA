#pragma once

// P-CAD saved as ASCII: "ACCEL_ASCII", then lists in round brackets.

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "ctrleda/core/Geometry.h"

namespace ctrleda::io::pcad {

using core::Coord;
using core::Point;

struct Node {
    std::string name;                 // the first word, in lower case
    std::vector<std::string> words;   // those after it
    std::vector<Node> inside;

    const Node* child(const char* called) const {
        for (const Node& one : inside) if (one.name == called) return &one;
        return nullptr;
    }
    std::string word(std::size_t i = 0) const { return i < words.size() ? words[i] : std::string(); }
    std::string of(const char* called) const { const Node* one = child(called); return one ? one->word() : std::string(); }
};

inline std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

inline Node parsePcad(const std::string& text) {
    std::size_t i = text.find('(');
    std::vector<Node> stack;
    stack.push_back({});
    bool named = true;   // the word that comes is the name of the list
    while (i < text.size()) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (c == '(') {
            if (stack.size() > 60) throw std::runtime_error("The file of P-CAD cannot be read: the file is damaged");
            stack.push_back({}), named = false, ++i;
        } else if (c == ')') {
            if (stack.size() < 2) throw std::runtime_error("The file of P-CAD cannot be read: the file is damaged");
            Node made = std::move(stack.back());
            stack.pop_back();
            stack.back().inside.push_back(std::move(made));
            named = true, ++i;
        } else {
            std::string word;
            if (c == '"') {
                for (++i; i < text.size() && text[i] != '"'; ++i) {
                    if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\\')) ++i;
                    word += text[i];
                }
                ++i;
            } else {
                while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '(' && text[i] != ')') word += text[i++];
            }
            if (!named) stack.back().name = lower(word), named = true;
            else stack.back().words.push_back(word);
        }
    }
    if (stack.size() != 1) throw std::runtime_error("The file of P-CAD cannot be read: the file is damaged");
    return std::move(stack.back());
}

// Lengths are in the unit of the file, or carry their own.
struct PcadUnits {
    double m_unit = 25400;

    void readUnit(const Node& top) {
        if (const Node* head = top.child("asciiheader")) m_unit = lower(head->of("fileunits")) == "mm" ? 1e6 : 25400;
    }
    Coord length(const std::string& value, const std::string& unit = {}) const {
        char* end = nullptr;
        const double number = std::strtod(value.c_str(), &end);
        const std::string own = lower(!unit.empty() && !std::isdigit(static_cast<unsigned char>(unit[0])) ? unit : end);
        const double nm = number * (own == "mm" ? 1e6 : own == "mil" ? 25400 : own == "in" ? 25.4e6 : own == "um" ? 1e3 : m_unit);
        if (!(std::abs(nm) < 1e13)) throw std::runtime_error("The file of P-CAD cannot be read: the file is damaged");
        return static_cast<Coord>(std::llround(nm));
    }
    Coord length(const Node& in, const char* called, Coord otherwise = 0) const {
        const Node* one = in.child(called);
        return one && !one->words.empty() ? length(one->word(0), one->word(1)) : otherwise;
    }
    // "(pt 1 2)", or with units "(pt 1 mm 2 mm)"
    Point point(const Node& pt) const {
        const std::vector<std::string>& w = pt.words;
        if (w.size() >= 4) return {length(w[0], w[1]), length(w[2], w[3])};
        return {length(pt.word(0)), length(pt.word(1))};
    }
    static std::vector<const Node*> pointsOf(const Node& in) {
        std::vector<const Node*> points;
        for (const Node& one : in.inside) if (one.name == "pt") points.push_back(&one);
        return points;
    }
    static double angle(const Node& in, const char* called = "rotation") { return std::strtod(in.of(called).c_str(), nullptr); }
};

}  // namespace ctrleda::io::pcad
