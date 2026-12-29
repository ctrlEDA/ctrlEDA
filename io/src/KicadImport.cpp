#include "KicadChecks.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/Jobs.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/core/Directives.h"

#include "ctrleda/core/Ellipse.h"
#include "ctrleda/core/BoardShape.h"
#include "ctrleda/core/PinSwap.h"
#include "ctrleda/core/Teardrops.h"
#include "ctrleda/core/Checked.h"
#include "ctrleda/core/CustomRules.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/core/OutlineFont.h"
#include "IntoBoard.h"

#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/StrokeFont.h"

#include "ctrleda/core/Zones.h"

#include "ctrleda/core/SchEdit.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/SheetLayout.h"

#include <utility>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <cstring>
#include <iomanip>
#include <locale>
#include <optional>
#include <tuple>
#include "ctrleda/core/Barcode.h"
#include <fstream>
#include <filesystem>
#include <functional>
#include "KicadLegacy.h"
#include <nlohmann/json.hpp>
#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <vector>

namespace ctrleda::io {
namespace {

// Millimetres of the file as the board keeps them; one no board can have is refused (core::fromMm would hold it to the largest).
core::Coord fromMm(double mm) { return core::checkedCoord(mm * 1e6); }


using namespace ctrleda::core;

// A node of an S-expression: an atom (text) or a list.
struct Node {
    bool isList = false;
    std::string text;
    std::vector<Node> items;

    const std::string& head() const {
        static const std::string empty;
        return isList && !items.empty() && !items[0].isList ? items[0].text : empty;
    }
    const Node* child(const std::string& name) const {
        for (const Node& item : items) {
            if (item.head() == name) {
                return &item;
            }
        }
        return nullptr;
    }
    // The n-th value after the head, as text ("" when missing).
    const std::string& value(std::size_t n) const {
        static const std::string empty;
        return n + 1 < items.size() && !items[n + 1].isList ? items[n + 1].text : empty;
    }
    double number(std::size_t n) const { return core::checkedNumber(value(n)); }
};

class Parser {
public:
    explicit Parser(const std::string& text) : m_text(text) {}

    Node parse(const char* what) {
        skipSpace();
        if (m_at >= m_text.size() || m_text[m_at] != '(') {
            throw std::runtime_error(std::string("This is not a KiCad ") + what);
        }
        Node root = list(what);
        if (m_text.find("ellipse") != std::string::npos) plainEllipses(root, root.head() == "kicad_symbol_lib");
        return root;
    }

private:
    // The ellipses of KiCad 11 as polygons and arcs, which everything here reads. The Y of a symbol points up in the file,
    // yet its angles are those of a sheet, whose Y points down.
    static void plainEllipses(Node& node, bool symbol) {
        for (std::size_t i = 0; i < node.items.size(); ++i) {
            Node& item = node.items[i];
            if (!item.isList) continue;
            const std::string kind = item.head(), front = kind.rfind("gr_", 0) == 0 ? "gr_" : kind.rfind("fp_", 0) == 0 ? "fp_" : "", shape = kind.substr(front.size());
            if (shape != "ellipse" && shape != "ellipse_arc") {
                plainEllipses(item, symbol || kind == "lib_symbols");
                continue;
            }
            const auto value = [&](const char* key) { const Node* there = item.child(key); return there ? there->number(0) : 0.0; };
            const Node* centre = item.child("center");
            if (!centre) continue;
            core::Ellipse ellipse{{}, value("major_radius") * 1e6, value("minor_radius") * 1e6, value("rotation_angle")};
            const double cx = centre->number(0), cy = centre->number(1);
            const auto word = [](const std::string& text) { Node made; made.text = text; return made; };
            const auto placed = [&](const char* key, Point p) {
                Node made;
                made.isList = true;
                made.items = {word(key), word(exact(cx + static_cast<double>(p.x) / 1e6)), word(exact(cy + (symbol ? -1 : 1) * static_cast<double>(p.y) / 1e6))};
                return made;
            };
            // What the shape says beside its form: its line, fill, layer, net, number.
            std::vector<Node> rest;
            static const std::set<std::string> form = {"center", "major_radius", "minor_radius", "rotation_angle", "start_angle", "end_angle"};
            for (std::size_t k = 1; k < item.items.size(); ++k) if (!item.items[k].isList || !form.count(item.items[k].head())) rest.push_back(item.items[k]);
            std::vector<Node> made;
            if (shape == "ellipse") {
                std::vector<Point> ring = core::ellipseOutline(ellipse);
                if (ring.empty()) continue;
                if (front.empty()) ring.push_back(ring.front());   // a closed polyline
                Node points, polygon;
                points.isList = polygon.isList = true;
                points.items.push_back(word("pts"));
                for (Point p : ring) points.items.push_back(placed("xy", p));
                polygon.items = {word(front.empty() ? "polyline" : front + "poly"), points};
                polygon.items.insert(polygon.items.end(), rest.begin(), rest.end());
                if (!item.child("fill") && !front.empty()) {
                    Node none;
                    none.isList = true, none.items = {word("fill"), word("no")};
                    polygon.items.push_back(none);
                }
                made.push_back(std::move(polygon));
            } else {
                for (const core::EllipsePiece& piece : core::ellipseArcs(ellipse, value("start_angle"), value("end_angle"))) {
                    Node arc;
                    arc.isList = true;
                    arc.items = {word(front + "arc"), placed("start", piece.a), placed("mid", piece.middle), placed("end", piece.b)};
                    arc.items.insert(arc.items.end(), rest.begin(), rest.end());
                    made.push_back(std::move(arc));
                }
            }
            node.items.erase(node.items.begin() + static_cast<std::ptrdiff_t>(i));
            node.items.insert(node.items.begin() + static_cast<std::ptrdiff_t>(i), made.begin(), made.end());
            i += made.size() - 1;
        }
    }
    static std::string exact(double value) {
        char text[40];
        std::snprintf(text, sizeof text, "%.6f", value);
        return text;
    }

    int m_depth = 0;
    void skipSpace() {
        while (m_at < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_at]))) {
            ++m_at;
        }
    }

    Node list(const char* what) {
        Node node;
        node.isList = true;
        // Lists in lists in lists: a real file has about twenty; without an end the program would run out of stack.
        if (++m_depth > 1000) throw std::runtime_error(std::string("The KiCad ") + what + " is damaged: its lists are nested too deep");
        ++m_at;  // (
        for (;;) {
            skipSpace();
            if (m_at >= m_text.size()) {
                throw std::runtime_error(std::string("The KiCad ") + what + " ends too early");
            }
            const char c = m_text[m_at];
            if (c == ')') {
                ++m_at;
                --m_depth;
                return node;
            }
            if (c == '(') {
                node.items.push_back(list(what));
            } else {
                node.items.push_back(atom());
                unescape(node.items.back().text);
            }
        }
    }

    // KiCad writes signs that mean something to it in names as words: "SDA{slash}SCL" is SDA/SCL.
    static void unescape(std::string& text) {
        if (text.find('{') == std::string::npos) return;
        static const std::pair<const char*, const char*> words[] = {{"{slash}", "/"}, {"{backslash}", "\\"}, {"{dblquote}", "\""}, {"{quote}", "'"}, {"{lt}", "<"}, {"{gt}", ">"}, {"{bar}", "|"}, {"{comma}", ","},
                                                                    {"{colon}", ":"}, {"{space}", " "}, {"{tab}", "\t"}, {"{return}", "\n"}, {"{dollar}", "$"}, {"{brace}", "{"}};
        std::string made;
        for (std::size_t i = 0; i < text.size();) {
            bool known = false;
            // After ~ ^ _ $ @ a brace holds what is written over, up, down or a variable.
            if (text[i] == '{' && (i == 0 || std::string("~^_$@").find(text[i - 1]) == std::string::npos)) {
                for (const auto& [word, sign] : words) {
                    if (text.compare(i, std::strlen(word), word) != 0) continue;
                    made += sign;
                    i += std::strlen(word);
                    known = true;
                    break;
                }
            }
            if (!known) made += text[i++];
        }
        text = made;
    }

    Node atom() {
        Node node;
        if (m_text[m_at] == '"') {
            ++m_at;
            while (m_at < m_text.size() && m_text[m_at] != '"') {
                if (m_text[m_at] == '\\' && m_at + 1 < m_text.size()) {
                    ++m_at;
                    if (m_text[m_at] == 'n') {  // a new line inside a text
                        node.text += '\n';
                        ++m_at;
                        continue;
                    }
                }
                node.text += m_text[m_at++];
            }
            ++m_at;  // closing quote
        } else {
            while (m_at < m_text.size() && !std::isspace(static_cast<unsigned char>(m_text[m_at])) &&
                   m_text[m_at] != '(' && m_text[m_at] != ')') {
                node.text += m_text[m_at++];
            }
        }
        return node;
    }

    const std::string& m_text;
    std::size_t m_at = 0;
};

// (jumper_pad_groups ("1" "3") ("2" "4")): the pads, or pins, a part joins inside itself.
std::vector<std::vector<std::string>> jumperGroups(const Node& node) {
    std::vector<std::vector<std::string>> groups;
    for (const Node& group : node.items) {
        std::vector<std::string> names;
        for (const Node& name : group.items) if (!name.isList) names.push_back(name.text);
        if (names.size() > 1) groups.push_back(names);
    }
    return groups;
}

}  // namespace

namespace {

// The chords of the arc through three points. Points on one line give the two straight pieces.
std::vector<std::pair<Point, Point>> arcChords(Point start, Point mid, Point end) {
    const double ax = static_cast<double>(start.x), ay = static_cast<double>(start.y);
    const double bx = static_cast<double>(mid.x), by = static_cast<double>(mid.y);
    const double cx = static_cast<double>(end.x), cy = static_cast<double>(end.y);
    const double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    const double scale = std::max({std::abs(ax - cx), std::abs(ay - cy), std::abs(ax - bx), std::abs(ay - by), 1.0});
    if (std::abs(d) < scale * scale * 1e-6) {
        return {{start, mid}, {mid, end}};
    }
    const double ux = ((ax * ax + ay * ay) * (by - cy) + (bx * bx + by * by) * (cy - ay) + (cx * cx + cy * cy) * (ay - by)) / d;
    const double uy = ((ax * ax + ay * ay) * (cx - bx) + (bx * bx + by * by) * (ax - cx) + (cx * cx + cy * cy) * (bx - ax)) / d;
    const double radius = std::hypot(ax - ux, ay - uy);
    const double pi = 3.14159265358979323846;
    const double a0 = std::atan2(ay - uy, ax - ux);
    double a1 = std::atan2(by - uy, bx - ux) - a0;
    double a2 = std::atan2(cy - uy, cx - ux) - a0;
    // Turn the same way from the start through the middle to the end.
    while (a1 < 0) a1 += 2 * pi;
    while (a2 < 0) a2 += 2 * pi;
    if (a1 > a2) {
        a1 -= 2 * pi;
        a2 -= 2 * pi;
    }
    const int pieces = std::max(4, static_cast<int>(std::ceil(std::abs(a2) / (pi / 8))));
    std::vector<std::pair<Point, Point>> chords;
    Point previous = start;
    for (int i = 1; i <= pieces; ++i) {
        const double angle = a0 + a2 * i / pieces;
        const Point next = i == pieces ? end
                                       : Point{toCoord(ux + radius * std::cos(angle)),
                                               toCoord(uy + radius * std::sin(angle))};
        chords.emplace_back(previous, next);
        previous = next;
    }
    return chords;
}

}  // namespace

namespace {

// Line width of a KiCad graphic: (width 0.12) in old files, (stroke (width 0.12) ...) in new ones.
Coord strokeWidth(const Node& item) {
    if (const Node* stroke = item.child("stroke")) {
        if (const Node* width = stroke->child("width")) return fromMm(width->number(0));
    }
    if (const Node* width = item.child("width")) return fromMm(width->number(0));
    return 0;
}

bool isFilled(const Node& item, bool byDefault) {
    if (const Node* fill = item.child("fill")) {
        // (fill solid), (fill yes), (fill (type solid)); "none" and "no" mean an outline.
        std::string kind = fill->value(0);
        if (const Node* type = fill->child("type")) kind = type->value(0);
        return kind != "none" && kind != "no";
    }
    return byDefault;
}

bool isHidden(const Node& item) {
    const auto hides = [](const Node& node) {
        if (const Node* hide = node.child("hide")) {
            if (hide->value(0) != "no") return true;
        }
        return std::any_of(node.items.begin(), node.items.end(), [](const Node& n) { return !n.isList && n.text == "hide"; });
    };
    if (hides(item)) return true;
    if (const Node* effects = item.child("effects")) return hides(*effects);
    return false;
}

// KiCad's Y axis points down, ctrlEDA's points up.
Point flipped(const Node& node) {
    return {fromMm(node.number(0)), -fromMm(node.number(1))};
}

std::string sexprText(const std::string& text) {
    std::string made = "\"";
    for (char c : text) {
        if (c == '\n') { made += "\\n"; continue; }
        if (c == '"' || c == '\\') made += '\\';
        made += c;
    }
    return made + "\"";
}

// Items KiCad draws from others - text boxes, tables, dimensions - as the plain lines and texts they are made of.
// `head` is "gr_" on a board and "fp_" in a footprint; an item that is none of these comes back as it is.
std::vector<Node> plainItems(const Node& item, const std::string& head) {
    const std::string& kind = item.head();
    std::vector<Node> made;
    const auto layerWords = [&] {
        std::string words;
        for (const char* which : {"layer", "layers"}) {
            const Node* named = item.child(which);
            for (std::size_t i = 1; named && i < named->items.size(); ++i) if (!named->items[i].isList) words += " " + sexprText(named->items[i].text);
        }
        return words.empty() ? std::string() : " (layers" + words + ")";
    };
    const auto say = [&](const std::string& text) { made.push_back(Parser(text).parse("drawing")); };
    const auto number = [](double value) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(10) << value;
        return out.str();
    };
    const auto line = [&](double x1, double y1, double x2, double y2, double width) {
        say("(" + head + "line (start " + number(x1) + " " + number(y1) + ") (end " + number(x2) + " " + number(y2) + ") (stroke (width " + number(width) + ") (type solid))" + layerWords() + ")");
    };
    const auto widthOf = [](const Node* stroke) { return stroke && stroke->child("width") ? stroke->child("width")->number(0) : 0.0; };
    const auto boxed = [&](const Node& box) {
        const Node *start = box.child("start"), *end = box.child("end"), *effects = box.child("effects");
        if (box.value(0).empty()) return;
        double left = 0, right = 0, top = 0, bottom = 0, turnedWidth = 0, turnedHeight = 0;
        if (start && end) {
            left = std::min(start->number(0), end->number(0)), right = std::max(start->number(0), end->number(0));
            top = std::min(start->number(1), end->number(1)), bottom = std::max(start->number(1), end->number(1));
        } else {   // turned by an odd angle: its four corners
            std::vector<std::pair<double, double>> corners;
            if (const Node* pts = box.child("pts")) for (const Node& point : pts->items) if (point.head() == "xy") corners.emplace_back(point.number(0), point.number(1));
            if (corners.size() < 4) return;
            left = right = (corners[0].first + corners[2].first) / 2, top = bottom = (corners[0].second + corners[2].second) / 2;
            turnedWidth = std::hypot(corners[1].first - corners[0].first, corners[1].second - corners[0].second);
            turnedHeight = std::hypot(corners[2].first - corners[1].first, corners[2].second - corners[1].second);
        }
        const Node* margins = box.child("margins");
        double size = 1, wide = 1;
        bool toLeft = false, toRight = false, toTop = false, toBottom = false, mirror = false;
        if (effects) {
            if (const Node* font = effects->child("font"); font && font->child("size")) size = font->child("size")->number(0), wide = font->child("size")->number(1);
            if (const Node* justify = effects->child("justify")) {
                for (const Node& word : justify->items) toLeft |= word.text == "left", toRight |= word.text == "right", toTop |= word.text == "top", toBottom |= word.text == "bottom", mirror |= word.text == "mirror";
            }
        }
        const double usual = 0.8 * size;   // KiCad's margin where the file gives none
        const double ml = margins ? margins->number(0) : usual, mt = margins ? margins->number(1) : usual, mr = margins ? margins->number(2) : usual, mb = margins ? margins->number(3) : usual;
        const double angle = box.child("angle") ? box.child("angle")->number(0) : 0;
        const bool across = std::abs(std::abs(std::fmod(angle, 180.0)) - 90) < 45;
        const double w = turnedWidth > 0 ? turnedWidth : across ? bottom - top : right - left, h = turnedWidth > 0 ? turnedHeight : across ? right - left : bottom - top;
        if (mirror) std::swap(toLeft, toRight);   // written from the other side, the text begins at the other edge
        const double dx = toLeft ? -w / 2 + ml : toRight ? w / 2 - mr : (ml - mr) / 2, dy = toTop ? -h / 2 + mt : toBottom ? h / 2 - mb : (mt - mb) / 2;
        const double c = std::cos(angle * 3.14159265358979323846 / 180), s = std::sin(angle * 3.14159265358979323846 / 180);
        // Broken into lines as wide as the box.
        const double room = w - ml - mr, letter = 0.85 * wide;
        std::string text, now;
        const auto length = [&](const std::string& words) { return toMm(textWidth(words, fromMm(size))) * (size > 0 ? letter / size : 1); };
        std::istringstream lines(box.value(0));
        for (std::string whole; std::getline(lines, whole);) {
            std::istringstream words(whole);
            now.clear();
            for (std::string word; std::getline(words, word, ' ');) {
                const std::string longer = now.empty() ? word : now + " " + word;
                if (!now.empty() && length(longer) > room) {
                    text += now + "\n";
                    now = word;
                } else {
                    now = longer;
                }
            }
            text += now + "\n";
        }
        if (!text.empty()) text.pop_back();
        Node label = Parser("(" + head + "text " + (head == "fp_" ? "user " : "") + sexprText(text) + " (at " + number((left + right) / 2 + dx * c + dy * s) + " " + number((top + bottom) / 2 - dx * s + dy * c) + " " + number(angle) + ")" + layerWords() + ")").parse("drawing");
        if (effects) label.items.push_back(*effects);
        made.push_back(label);
    };
    if (kind == head + "text_box") {
        boxed(item);
        const Node *start = item.child("start"), *end = item.child("end"), *border = item.child("border");
        const double width = widthOf(item.child("stroke"));
        if (const Node* pts = item.child("pts"); pts && !start && (border ? border->value(0) == "yes" : width > 0)) {
            Node frame = Parser("(" + head + "poly (stroke (width " + number(std::max(width, 0.0)) + ") (type solid)) (fill no)" + layerWords() + ")").parse("drawing");
            frame.items.push_back(*pts);
            made.push_back(frame);
        }
        if (start && end && (border ? border->value(0) == "yes" : width > 0)) {
            say("(" + head + "rect (start " + number(start->number(0)) + " " + number(start->number(1)) + ") (end " + number(end->number(0)) + " " + number(end->number(1)) + ") (stroke (width " + number(std::max(width, 0.0)) +
                ") (type solid)) (fill no)" + layerWords() + ")");
        }
        return made;
    }
    if (kind == "table" && item.child("cells")) {
        const Node *border = item.child("border"), *separators = item.child("separators");
        const auto yes = [](const Node* owner, const char* name) { return owner && owner->child(name) && owner->child(name)->value(0) == "yes"; };
        const double inner = widthOf(separators ? separators->child("stroke") : nullptr), outer = widthOf(border ? border->child("stroke") : nullptr);
        double left = 1e9, right = -1e9, top = 1e9, bottom = -1e9;
        for (const Node& cell : item.child("cells")->items) {
            const Node *start = cell.child("start"), *end = cell.child("end");
            if (!start || !end) continue;
            left = std::min(left, start->number(0)), right = std::max(right, end->number(0)), top = std::min(top, start->number(1)), bottom = std::max(bottom, end->number(1));
        }
        if (left > right) {   // turned by an odd angle: each cell with its own four sides
            for (const Node& cell : item.child("cells")->items) {
                boxed(cell);
                std::vector<std::pair<double, double>> corners;
                if (const Node* pts = cell.child("pts")) for (const Node& point : pts->items) if (point.head() == "xy") corners.emplace_back(point.number(0), point.number(1));
                for (std::size_t i = 0; i < corners.size() && (yes(border, "external") || yes(separators, "rows")); ++i) {
                    line(corners[i].first, corners[i].second, corners[(i + 1) % corners.size()].first, corners[(i + 1) % corners.size()].second, inner);
                }
            }
            return made;
        }
        bool first = true;
        double headEnd = top;
        for (const Node& cell : item.child("cells")->items) {
            const Node *start = cell.child("start"), *end = cell.child("end"), *span = cell.child("span");
            if (!start || !end || (span && (span->number(0) == 0 || span->number(1) == 0))) continue;   // hidden under its neighbour
            if (first) headEnd = end->number(1), first = false;
            boxed(cell);
            if (yes(separators, "cols") && end->number(0) < right - 1e-6) line(end->number(0), start->number(1), end->number(0), end->number(1), inner);
            const bool underHead = std::abs(end->number(1) - headEnd) < 1e-6 && yes(border, "header");
            if ((yes(separators, "rows") || underHead) && end->number(1) < bottom - 1e-6) line(start->number(0), end->number(1), end->number(0), end->number(1), underHead ? outer : inner);
        }
        if (yes(border, "external")) line(left, top, right, top, outer), line(right, top, right, bottom, outer), line(right, bottom, left, bottom, outer), line(left, bottom, left, top, outer);
        return made;
    }
    if (kind == "dimension" && item.child("pts")) {
        std::vector<std::pair<double, double>> at;
        for (const Node& point : item.child("pts")->items) if (point.head() == "xy") at.emplace_back(point.number(0), point.number(1));
        const Node* style = item.child("style");
        const auto styled = [&](const char* name, double otherwise) { const Node* one = style ? style->child(name) : nullptr; return one ? one->number(0) : otherwise; };
        const double width = styled("thickness", 0.1), arrow = styled("arrow_length", 1.27), beyond = styled("extension_height", 0.58), away = styled("extension_offset", 0);
        const Node* words = item.child(head == "fp_" ? "fp_text" : "gr_text");
        if (words) made.push_back(*words);
        const std::string type = item.child("type") ? item.child("type")->value(0) : "aligned";
        const auto barbs = [&](double x, double y, double dx, double dy) {   // an arrow with its tip at x, y, its shaft along dx, dy
            for (double turn : {27.5, -27.5}) {
                const double a = turn * 3.14159265358979323846 / 180, bx = dx * std::cos(a) - dy * std::sin(a), by = dx * std::sin(a) + dy * std::cos(a);
                line(x, y, x + bx * arrow, y + by * arrow, width);
            }
        };
        if (at.size() < 2) return made;
        const auto [x1, y1] = at[0];
        const auto [x2, y2] = at[1];
        const double length = std::hypot(x2 - x1, y2 - y1);
        if (length <= 0) return made;
        if (type == "center") {
            const double dx = x2 - x1, dy = y2 - y1;
            line(x1 - dx, y1 - dy, x1 + dx, y1 + dy, width);
            line(x1 + dy, y1 - dx, x1 - dy, y1 + dx, width);
        } else if (type == "leader" || type == "radial") {
            line(x1, y1, x2, y2, width);
            if (type == "leader") barbs(x1, y1, (x2 - x1) / length, (y2 - y1) / length);
            else barbs(x2, y2, (x1 - x2) / length, (y1 - y2) / length);
        } else {
            const double height = item.child("height") ? item.child("height")->number(0) : 0;
            double nx = -(y2 - y1) / length, ny = (x2 - x1) / length, ax, ay, bx, by;
            if (type == "orthogonal") {
                const bool upright = item.child("orientation") && item.child("orientation")->number(0) == 1;
                nx = upright ? 1 : 0, ny = upright ? 0 : 1;
                ax = upright ? x1 + height : x1, ay = upright ? y1 : y1 + height;
                bx = upright ? ax : x2, by = upright ? y2 : ay;
            } else {
                ax = x1 + nx * height, ay = y1 + ny * height, bx = x2 + nx * height, by = y2 + ny * height;
            }
            for (const auto& [fx, fy, tx, ty] : {std::tuple{x1, y1, ax, ay}, std::tuple{x2, y2, bx, by}}) {
                const double far = (tx - fx) * nx + (ty - fy) * ny, sign = far < 0 ? -1 : 1;
                if (std::abs(far) > away) line(fx + nx * away * sign, fy + ny * away * sign, tx + nx * beyond * sign, ty + ny * beyond * sign, width);
            }
            const double span = std::hypot(bx - ax, by - ay);
            if (span > 0) {
                const double dx = (bx - ax) / span, dy = (by - ay) / span;
                // A text on the bar interrupts it.
                double gap = 0;
                if (words && styled("text_position_mode", 0) == 1) {
                    const Node* effects = words->child("effects");
                    const Node* font = effects ? effects->child("font") : nullptr;
                    const double size = font && font->child("size") ? font->child("size")->number(0) : 1;
                    gap = std::min(toMm(textWidth(words->value(head == "fp_" ? 1 : 0), fromMm(size))) * 0.85 + size, span);
                }
                const double half = (span - gap) / 2;
                if (gap > 0) {
                    if (half > 0) line(ax, ay, ax + dx * half, ay + dy * half, width), line(bx - dx * half, by - dy * half, bx, by, width);
                } else {
                    line(ax, ay, bx, by, width);
                }
                barbs(ax, ay, dx, dy);
                barbs(bx, by, -dx, -dy);
            }
        }
        return made;
    }
    return {item};
}

// The drawings of a footprint: everything that is not a pad.
void readFootprintGraphics(const Node& whole, Footprint& footprint) {
    std::vector<Node> items;
    for (const Node& item : whole.items) {
        if (item.head() != "fp_text_box" && item.head() != "table" && item.head() != "dimension") {
            items.push_back(item);
            continue;
        }
        for (Node& one : plainItems(item, "fp_")) items.push_back(std::move(one));
    }
    for (const Node& item : items) {
        const std::string& kind = item.head();
        const bool text = kind == "fp_text" || kind == "property";
        if (kind != "fp_line" && kind != "fp_rect" && kind != "fp_circle" && kind != "fp_arc" && kind != "fp_poly" && !text) {
            continue;
        }
        const Node* layerNode = item.child("layer") ? item.child("layer") : item.child("layers");
        FootprintGraphic graphic;
        if (!layerNode || !parseDrawLayer(layerNode->value(0), graphic.layer, graphic.back)) {
            continue;  // copper drawings and layers this program does not have
        }
        graphic.width = strokeWidth(item);

        if (kind == "fp_line" && item.child("start") && item.child("end")) {
            graphic.a = flipped(*item.child("start"));
            graphic.b = flipped(*item.child("end"));
            footprint.graphics.push_back(graphic);
        } else if (kind == "fp_rect" && item.child("start") && item.child("end")) {
            const Point a = flipped(*item.child("start")), b = flipped(*item.child("end"));
            graphic.kind = FootprintGraphic::Kind::Polygon;
            graphic.filled = isFilled(item, false);
            graphic.points = {a, {b.x, a.y}, b, {a.x, b.y}};
            footprint.graphics.push_back(graphic);
        } else if (kind == "fp_circle" && item.child("center") && item.child("end")) {
            graphic.kind = FootprintGraphic::Kind::Circle;
            graphic.a = flipped(*item.child("center"));
            const Point rim = flipped(*item.child("end"));
            graphic.radius = toCoord(std::hypot(static_cast<double>(rim.x - graphic.a.x),
                                                                        static_cast<double>(rim.y - graphic.a.y)));
            graphic.filled = isFilled(item, false);
            footprint.graphics.push_back(graphic);
        } else if (kind == "fp_arc" && item.child("start") && item.child("end")) {
            std::vector<std::pair<Point, Point>> chords;
            // An arc stays one drawing: its two ends and how high it bows. One that comes back to its
            // start (nearly a whole circle) has no such form and is kept as short lines.
            const auto asArc = [&](Point start, Point through, Point end) {
                const Coord bow = arcBow(start, end, through);
                const double chord = std::hypot(static_cast<double>(end.x - start.x), static_cast<double>(end.y - start.y));
                if (bow == 0 || chord < 10'000 || std::abs(static_cast<double>(bow)) > 20 * chord) return false;
                graphic.kind = FootprintGraphic::Kind::Arc;
                graphic.a = start;
                graphic.b = end;
                graphic.radius = bow;
                footprint.graphics.push_back(graphic);
                return true;
            };
            if (item.child("mid")) {
                if (asArc(flipped(*item.child("start")), flipped(*item.child("mid")), flipped(*item.child("end")))) continue;
                chords = arcChords(flipped(*item.child("start")), flipped(*item.child("mid")), flipped(*item.child("end")));
            } else if (const Node* angle = item.child("angle")) {
                // The old form: (start) is the centre, (end) the first point, turned by the angle.
                const Node& centre = *item.child("start");
                const Node& first = *item.child("end");
                const double cx = centre.number(0), cy = centre.number(1);
                const double dx = first.number(0) - cx, dy = first.number(1) - cy;
                const double sweep = angle->number(0) * 3.14159265358979323846 / 180.0;
                const auto turned = [&](double a) { return Point{fromMm(cx + dx * std::cos(a) - dy * std::sin(a)), -fromMm(cy + dx * std::sin(a) + dy * std::cos(a))}; };
                if (std::abs(sweep) < 2 * 3.14159265358979323846 && asArc(flipped(first), turned(sweep / 2), turned(sweep))) continue;
                const int pieces = std::max(4, static_cast<int>(std::ceil(std::abs(sweep) / (3.14159265358979323846 / 8))));
                Point previous = flipped(first);
                for (int i = 1; i <= pieces; ++i) {
                    const double a = sweep * i / pieces;
                    const Point next = {fromMm(cx + dx * std::cos(a) - dy * std::sin(a)), -fromMm(cy + dx * std::sin(a) + dy * std::cos(a))};
                    chords.emplace_back(previous, next);
                    previous = next;
                }
            }
            for (const auto& [from, to] : chords) {
                graphic.a = from;
                graphic.b = to;
                footprint.graphics.push_back(graphic);
            }
        } else if (kind == "fp_poly" && item.child("pts")) {
            graphic.kind = FootprintGraphic::Kind::Polygon;
            graphic.filled = isFilled(item, true);
            for (const Node& point : item.child("pts")->items) {
                if (point.head() == "xy") graphic.points.push_back(flipped(point));
            }
            if (graphic.points.size() >= 3) footprint.graphics.push_back(graphic);
        } else if (text) {
            // (fp_text reference "REF**" ...), (fp_text user "${REFERENCE}" ...),
            // (property "Reference" "REF**" ...). Hidden texts are left out.
            if (isHidden(item)) continue;
            const std::string& what = item.value(0);
            std::string content = item.value(1);
            if (kind == "property" && what != "Reference" && what != "Value") continue;
            if (what == "reference" || what == "Reference") content = "${REFERENCE}";
            if (what == "value" || what == "Value") content = "${VALUE}";
            if (content.empty()) continue;
            graphic.kind = FootprintGraphic::Kind::Text;
            graphic.text = content;
            if (const Node* at = item.child("at")) {
                graphic.a = flipped(*at);
                graphic.rotation = at->number(2);
            }
            graphic.size = fromMm(1.0);
            if (const Node* effects = item.child("effects")) {
                if (const Node* font = effects->child("font")) {
                    if (const Node* size = font->child("size")) {
                        graphic.size = fromMm(size->number(0));
                        // (size height width): letters narrower or wider than they are tall.
                        const double tall = size->number(0), wide = size->number(1);
                        // KiCad's letters differ in width and take about 0.85 of their nominal width on
                        // average; the lettering here gives every letter the same room.
                        if (tall > 0 && wide > 0) graphic.stretch = std::clamp(0.85 * wide / tall, 0.3, 3.0);
                    }
                    if (const Node* thickness = font->child("thickness")) graphic.width = fromMm(thickness->number(0));
                    // (face "Arial"): a font drawn as outlines (KiCad 7 and later). Its letters take the width they
                    // have, so only the ratio of the size is kept; bold when asked and the font has a bold face.
                    if (const Node* face = font->child("face"); face && !face->value(0).empty()) {
                        graphic.font = face->value(0);
                        if (const Node* size = font->child("size"); size && size->number(0) > 0 && size->number(1) > 0) {
                            graphic.stretch = std::clamp(size->number(1) / size->number(0), 0.3, 3.0);
                        }
                        const Node* bold = font->child("bold");
                        const bool heavy = bold && (bold->items.size() < 2 || bold->value(0) != "no");
                        if (heavy && outlineFontAvailable(graphic.font + " Bold")) graphic.font += " Bold";
                    }
                }
                // (justify left|right top|bottom mirror): where the text stands against its place, and written mirrored.
                if (const Node* justify = effects->child("justify")) {
                    for (std::size_t n = 0; n + 1 < justify->items.size(); ++n) {
                        const std::string& word = justify->value(n);
                        if (word == "left") graphic.align = -1;
                        if (word == "right") graphic.align = 1;
                        // (justify bottom): the text stands on its place; top: it hangs under it.
                        if (word == "bottom") graphic.valign = -1;
                        if (word == "top") graphic.valign = 1;
                        if (word == "mirror") graphic.mirrored = true;
                    }
                }
                // KiCad writes "mirror" at every text on the back, where a text is mirrored anyway;
                // here it means the unusual: mirrored on the front, or readable from the front on the back.
                if (graphic.back) graphic.mirrored = !graphic.mirrored;
            }
            footprint.graphics.push_back(graphic);
        }
    }
}

}  // namespace

KicadModel kicadFootprintModel(const std::string& text) {
    KicadModel model;
    const Node root = Parser(text).parse("footprint");
    const Node* node = root.child("model");
    if (!node) {
        return model;
    }
    model.file = node->value(0);
    const auto read = [&](const char* name, double* into) {
        const Node* part = node->child(name);
        const Node* xyz = part ? part->child("xyz") : nullptr;
        if (xyz) {
            for (int i = 0; i < 3; ++i) {
                into[i] = xyz->number(static_cast<std::size_t>(i));
            }
        }
    };
    read("offset", model.offset);
    read("rotate", model.rotate);
    read("scale", model.scale);
    return model;
}

namespace {
// Parts of a pad that do not hang together with it, by the index of the pad.
using FurtherParts = std::vector<std::pair<std::size_t, std::vector<Point>>>;
Footprint footprintFromNode(const Node& root, bool onBack = false, double placedAt = 0, FurtherParts* further = nullptr);
// (remove_unused_layers yes) of a pad or a via; before KiCad 8 the bare words.
bool onlyUsedInner(const Node& item) {
    if (const Node* said = item.child("remove_unused_layers")) return said->value(0) != "no";
    return std::any_of(item.items.begin(), item.items.end(), [](const Node& one) { return !one.isList && one.text == "remove_unused_layers"; });
}
}

Footprint importKicadFootprint(const std::string& text) {
    const Node root = Parser(text).parse("footprint");
    if (root.head() != "footprint" && root.head() != "module") {
        throw std::runtime_error("This is not a KiCad footprint");
    }
    return footprintFromNode(root);
}

namespace {

// The outline of a pad in its footprint, its shape turned by `angle` degrees and every side moved out
// by `grow` (in by a negative one): a box with round corners, a circle, a stadium or its polygon.
std::vector<Point> padOutlineInFootprint(const Pad& pad, double angle, Coord grow) {
    const double pi = 3.14159265358979323846;
    const double w = static_cast<double>(pad.width) / 2 + static_cast<double>(grow);
    const double h = static_cast<double>(pad.height) / 2 + static_cast<double>(grow);
    std::vector<std::pair<double, double>> local;
    if (pad.shape == PadShape::Polygon && pad.outline.size() >= 3) {
        for (Point p : pad.outline) local.emplace_back(static_cast<double>(p.x), static_cast<double>(p.y));
    } else if (w > 0 && h > 0) {
        // Round corners: the stadium and the circle are boxes whose corners are as round as they can be.
        double r = pad.shape == PadShape::Circle || pad.shape == PadShape::Oval ? std::min(w, h)
                   : pad.shape == PadShape::RoundRect ? std::clamp(pad.cornerRatio, 0.0, 0.5) * std::min(pad.width, pad.height) + static_cast<double>(grow)
                                                       : 0.0;
        r = std::clamp(r, 0.0, std::min(w, h));
        const double cx[4] = {w - r, -(w - r), -(w - r), w - r}, cy[4] = {h - r, h - r, -(h - r), -(h - r)};
        for (int corner = 0; corner < 4; ++corner) {
            if (r <= 0) {
                local.emplace_back(cx[corner], cy[corner]);
                continue;
            }
            for (int step = 0; step <= 6; ++step) {
                const double a = (corner * 90.0 + step * 15.0) * pi / 180.0;
                local.emplace_back(cx[corner] + r * std::cos(a), cy[corner] + r * std::sin(a));
            }
        }
    }
    const double c = std::cos(angle * pi / 180.0), s = std::sin(angle * pi / 180.0);
    std::vector<Point> placed;
    for (const auto& [x, y] : local) {
        placed.push_back({pad.offset.x + toCoord(x * c - y * s), pad.offset.y + toCoord(x * s + y * c)});
    }
    return placed;
}

// One stroke of copper as a pad without a name: a stadium from `a` to `b`.
Pad copperStroke(Point a, Point b, Coord width) {
    Pad pad;
    pad.type = PadType::Smd;
    pad.shape = PadShape::Oval;
    const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
    pad.offset = {(a.x + b.x) / 2, (a.y + b.y) / 2};
    pad.width = toCoord(std::hypot(dx, dy)) + width;
    pad.height = width;
    pad.rotation = std::atan2(dy, dx) * 180 / 3.14159265358979323846;
    if (a == b) pad.shape = PadShape::Circle, pad.rotation = 0;
    return pad;
}

Pad copperArea(const std::vector<Point>& points) {
    Pad pad;
    pad.type = PadType::Smd;
    pad.shape = PadShape::Polygon;
    Point low = points[0], high = points[0];
    for (Point p : points) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    pad.offset = {(low.x + high.x) / 2, (low.y + high.y) / 2};
    pad.width = high.x - low.x, pad.height = high.y - low.y;
    for (Point p : points) pad.outline.push_back({p.x - pad.offset.x, p.y - pad.offset.y});
    return pad;
}

// The copper a drawing makes, as pads: strokes as stadiums, filled shapes as they are.
std::vector<Pad> copperOf(const FootprintGraphic& graphic, double turned = 0) {
    std::vector<Pad> pads;
    const auto along = [&](const std::vector<Point>& path, bool close, Coord width) {
        for (std::size_t i = 1; i < path.size(); ++i) pads.push_back(copperStroke(path[i - 1], path[i], width));
        if (close && path.size() > 2) pads.push_back(copperStroke(path.back(), path.front(), width));
    };
    if (graphic.kind == FootprintGraphic::Kind::Line) {
        along({graphic.a, graphic.b}, false, std::max<Coord>(graphic.width, 1000));
    } else if (graphic.kind == FootprintGraphic::Kind::Arc) {
        along(graphicPath(graphic), false, std::max<Coord>(graphic.width, 1000));
    } else if (graphic.kind == FootprintGraphic::Kind::Circle) {
        if (graphic.filled) {
            pads.push_back(copperStroke(graphic.a, graphic.a, 2 * graphic.radius + graphic.width));
        } else {
            std::vector<Point> ring;
            for (int i = 0; i < 48; ++i) {
                const double angle = i * 3.14159265358979323846 / 24;
                ring.push_back({graphic.a.x + toCoord(static_cast<double>(graphic.radius) * std::cos(angle)), graphic.a.y + toCoord(static_cast<double>(graphic.radius) * std::sin(angle))});
            }
            along(ring, true, std::max<Coord>(graphic.width, 1000));
        }
    } else if (graphic.kind == FootprintGraphic::Kind::Polygon) {
        if (graphic.filled) pads.push_back(copperArea(graphic.points));
        if (!graphic.filled || graphic.width > 20'000) along(graphic.points, true, std::max<Coord>(graphic.width, 1000));
    } else if (graphic.kind == FootprintGraphic::Kind::Text) {
        PlacedGraphic placed;
        placed.graphic = &graphic;
        placed.back = graphic.back;
        placed.points = {graphic.a};
        placed.text = graphic.text;
        placed.rotation = graphic.rotation - turned;
        for (const auto& [from, to] : placedTextStrokes(placed)) pads.push_back(copperStroke(from, to, textPenWidth(graphic)));
    }
    return pads;
}

// What a footprint draws in copper: the bridge of a net tie, an aerial, a coil, letters. Each stroke is a pad without
// a name behind the real pads, without an opening in the mask or the stencil.
void readFootprintCopper(const Node& root, Footprint& footprint, bool onBack, double placedAt) {
    for (const Node& item : root.items) {
        if (item.head().rfind("fp_", 0) != 0) continue;
        for (const char* which : {"layer", "layers"}) {
            const Node* named = item.child(which);
            for (std::size_t i = 1; named && i < named->items.size(); ++i) {
                const std::string layer = named->items[i].text;
                if (layer != "F.Cu" && layer != "B.Cu") continue;
                const bool back = layer == "B.Cu";
                Node copy = item, one;
                std::erase_if(copy.items, [](const Node& n) { return n.head() == "layer" || n.head() == "layers"; });
                Node place, word, name;
                place.isList = true;
                word.text = "layer", name.text = back ? "B.SilkS" : "F.SilkS";   // read as a drawing first
                place.items = {word, name};
                copy.items.push_back(place);
                one.isList = true;
                one.items.push_back(copy);
                Footprint read;
                readFootprintGraphics(one, read);
                for (const FootprintGraphic& graphic : read.graphics) {
                    for (Pad pad : copperOf(graphic, placedAt)) {
                        if (onBack) {   // the file has it as it lies on the board; a part on the back is kept mirrored
                            pad.offset.x = -pad.offset.x, pad.rotation = -pad.rotation;
                            for (Point& p : pad.outline) p.x = -p.x;
                        }
                        pad.opposite = back != onBack;
                        pad.noPaste = true;
                        pad.maskExpansion = -std::max(pad.width, pad.height);
                        footprint.pads.push_back(pad);
                    }
                }
            }
        }
    }
}

// How far the copper of a pad stands from its place, along its own sides: (drill 1 (offset 0.5 0)).
Point copperAside(const Node& pad) {
    const Node* drill = pad.child("drill");
    const Node* aside = drill ? drill->child("offset") : nullptr;
    return aside ? Point{fromMm(aside->number(0)), -fromMm(aside->number(1))} : Point{};
}

// The place `at` of a pad moved by that, the pad being turned as it is in the footprint.
Point shiftedPlace(const Node& pad, Point at, double placedAt) {
    const Point shift = copperAside(pad);
    const Node* place = pad.child("at");
    const double turn = ((place ? place->number(2) : 0) - placedAt) * 3.14159265358979323846 / 180;
    return {at.x + toCoord(static_cast<double>(shift.x) * std::cos(turn) - static_cast<double>(shift.y) * std::sin(turn)),
            at.y + toCoord(static_cast<double>(shift.x) * std::sin(turn) + static_cast<double>(shift.y) * std::cos(turn))};
}

// What is drawn for a pad of its own shape: (primitives (gr_poly ...) (gr_line ...) ...), around its middle, Y up.
std::vector<CopperPiece> primitivesOf(const Node& item) {
    std::vector<CopperPiece> pieces;
    const Node* primitives = item.child("primitives");
    if (!primitives) return pieces;
    const auto at = [](const Node& node) { return Point{fromMm(node.number(0)), -fromMm(node.number(1))}; };
    const auto arc = [&](const Node& from, std::vector<Point>& into) {
        const Node *start = from.child("start"), *mid = from.child("mid"), *end = from.child("end");
        if (!start || !mid || !end) return;
        for (const auto& [a, b] : arcChords(at(*start), at(*mid), at(*end))) {
            if (into.empty() || !(into.back() == a)) into.push_back(a);
            into.push_back(b);
        }
    };
    for (const Node& drawing : primitives->items) {
        if (!drawing.isList) continue;
        const std::string& kind = drawing.head();
        CopperPiece piece;
        const Node* width = drawing.child("width");
        if (const Node* stroke = drawing.child("stroke"); !width && stroke) width = stroke->child("width");
        piece.width = width ? std::max<Coord>(0, fromMm(width->number(0))) : 0;
        const Node *start = drawing.child("start"), *end = drawing.child("end"), *pts = drawing.child("pts");
        const Node* fill = drawing.child("fill");
        const bool filled = fill && fill->value(0) != "no" && fill->value(0) != "none";
        if (kind == "gr_poly" && pts) {
            for (const Node& point : pts->items) {
                if (point.head() == "xy") piece.points.push_back(at(point));
                else if (point.head() == "arc") arc(point, piece.points);
            }
            piece.filled = !fill || filled;   // before KiCad 6 it was not said: a polygon of a pad was always full
            if (piece.points.size() < 3) continue;
        } else if (kind == "gr_line" && start && end) {
            piece.closed = false, piece.points = {at(*start), at(*end)};
        } else if (kind == "gr_arc") {
            piece.closed = false;
            arc(drawing, piece.points);
            if (piece.points.empty() && start && end && drawing.child("angle")) {
                // As KiCad 5 wrote it: the middle, the first point and the angle, clockwise as seen.
                const Point middle = at(*start), first = at(*end);
                const double sweep = -drawing.child("angle")->number(0) * 3.14159265358979323846 / 180, dx = static_cast<double>(first.x - middle.x), dy = static_cast<double>(first.y - middle.y);
                const int steps = std::max(4, static_cast<int>(std::ceil(std::abs(sweep) / 0.1)));
                for (int i = 0; i <= std::min(steps, 720); ++i) {
                    const double a = sweep * i / std::min(steps, 720);
                    piece.points.push_back({middle.x + toCoord(dx * std::cos(a) - dy * std::sin(a)), middle.y + toCoord(dx * std::sin(a) + dy * std::cos(a))});
                }
            }
        } else if (kind == "gr_circle" && drawing.child("center") && end) {
            const Point middle = at(*drawing.child("center")), rim = at(*end);
            piece.points = circleOutline(middle, toCoord(std::hypot(static_cast<double>(rim.x - middle.x), static_cast<double>(rim.y - middle.y))));
            piece.filled = filled || piece.width == 0;
        } else if (kind == "gr_rect" && start && end) {
            const Point a = at(*start), b = at(*end);
            piece.points = {a, {b.x, a.y}, b, {a.x, b.y}};
            piece.filled = filled || piece.width == 0;
        } else if (kind == "gr_curve" && pts) {
            std::vector<Vec2> control;
            for (const Node& point : pts->items) if (point.head() == "xy") control.push_back(toVec(at(point)));
            if (control.size() != 4) continue;
            for (int i = 0; i <= 32; ++i) {
                const double t = i / 32.0, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
                piece.points.push_back({toCoord(a * control[0].x + b * control[1].x + c * control[2].x + d * control[3].x), toCoord(a * control[0].y + b * control[1].y + c * control[2].y + d * control[3].y)});
            }
            piece.closed = false;
        } else {
            continue;   // gr_bbox, gr_vector: help for KiCad, no copper
        }
        if (!piece.points.empty() && (piece.width > 0 || (piece.closed && piece.filled))) pieces.push_back(std::move(piece));
    }
    return pieces;
}
bool sameArea(const std::vector<Point>& a, const std::vector<Point>& b) {
    const auto area = [](const std::vector<Point>& ring) {
        double twice = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Vec2 p = toVec(ring[i]), q = toVec(ring[(i + 1) % ring.size()]);
            twice += p.x * q.y - q.x * p.y;
        }
        return std::abs(twice);
    };
    return std::abs(area(a) - area(b)) <= 1e-9 * area(b);
}

// The copper of a pad from what a pad, or one layer of its padstack, says of its shape: size, corners, chamfers, primitives.
// `further`: parts of a shape of its own that do not hang together with the first, the largest.
// `pad` has the width and the height; its hole decides how a shape beside it is kept.
void shapeFromNode(const Node& item, const std::string& shape, Pad& pad, double placedAt, bool moves, std::vector<std::vector<Point>>* further = nullptr) {
    pad.shape = shape == "circle" ? PadShape::Circle : shape == "oval" ? PadShape::Oval : shape == "roundrect" ? PadShape::RoundRect : PadShape::Rect;
    pad.outline.clear();
    if (const Node* ratio = item.child("roundrect_rratio")) pad.cornerRatio = std::clamp(ratio->number(0), 0.0, 0.5);
    // Shapes that are no box, circle or stadium become the polygon of their corners (KiCad's Y points down).
    const Coord halfW = pad.width / 2, halfH = pad.height / 2;
    const Node* chamferRatio = item.child("chamfer_ratio");
    const Node* chamferAt = item.child("chamfer");
    if (shape == "trapezoid") {
        const Node* delta = item.child("rect_delta");
        const Coord ddx = delta ? fromMm(delta->number(0)) / 2 : 0, ddy = delta ? fromMm(delta->number(1)) / 2 : 0;
        if (ddx != 0 || ddy != 0) {
            pad.shape = PadShape::Polygon;
            pad.outline = {{-halfW - ddy, -(halfH + ddx)}, {halfW + ddy, -(halfH - ddx)}, {halfW - ddy, -(-halfH + ddx)}, {-halfW + ddy, -(-halfH - ddx)}};
        }
    } else if (shape == "roundrect" && chamferRatio && chamferAt && chamferRatio->number(0) > 0) {
        const Coord cut = toCoord(std::clamp(chamferRatio->number(0), 0.0, 0.5) * static_cast<double>(std::min(pad.width, pad.height)));
        bool topLeft = false, topRight = false, bottomLeft = false, bottomRight = false;
        for (std::size_t i = 1; i < chamferAt->items.size(); ++i) {
            const std::string& corner = chamferAt->items[i].text;
            topLeft = topLeft || corner == "top_left";
            topRight = topRight || corner == "top_right";
            bottomLeft = bottomLeft || corner == "bottom_left";
            bottomRight = bottomRight || corner == "bottom_right";
        }
        if (cut > 0 && (topLeft || topRight || bottomLeft || bottomRight)) {
            pad.shape = PadShape::Polygon;
            // Round the way from the lower left; "top" in KiCad is up here too once Y is turned.
            const auto corner = [&](bool cutIt, Point at, Point alongFirst, Point alongSecond) {
                if (cutIt) {
                    pad.outline.push_back({at.x + alongFirst.x * cut, at.y + alongFirst.y * cut});
                    pad.outline.push_back({at.x + alongSecond.x * cut, at.y + alongSecond.y * cut});
                } else {
                    pad.outline.push_back(at);
                }
            };
            corner(bottomLeft, {-halfW, -halfH}, {0, 1}, {1, 0});
            corner(bottomRight, {halfW, -halfH}, {-1, 0}, {0, 1});
            corner(topRight, {halfW, halfH}, {0, -1}, {-1, 0});
            corner(topLeft, {-halfW, halfH}, {1, 0}, {0, -1});
        }
    } else if (shape == "custom") {
        // Its anchor and everything drawn over it, as one shape.
        const std::vector<CopperPiece> drawn = primitivesOf(item);
        const Node* options = item.child("options");
        const Node* anchor = options ? options->child("anchor") : nullptr;
        const bool round = anchor && anchor->value(0) == "circle";
        pad.shape = round ? PadShape::Circle : PadShape::Rect;
        if (!drawn.empty()) {
            std::vector<CopperPiece> all = drawn;
            // One of a hundredth of a millimetre is there because KiCad wants an anchor, and is no copper anybody makes.
            if (std::max(pad.width, pad.height) > 10'000) all.push_back({round ? circleOutline({0, 0}, halfW) : std::vector<Point>{{-halfW, -halfH}, {halfW, -halfH}, {halfW, halfH}, {-halfW, halfH}}});
            std::vector<std::vector<Point>> outlines = unitedOutlines(all);
            // One polygon with the anchor in it stays as it is written, corner by corner.
            if (drawn.size() == 1 && drawn[0].closed && drawn[0].filled && drawn[0].width == 0 && outlines.size() == 1 && sameArea(outlines[0], drawn[0].points)) outlines[0] = drawn[0].points;
            if (!outlines.empty()) {
                pad.outline = std::move(outlines.front());
                pad.shape = PadShape::Polygon;
                Coord left = 0, right = 0, low = 0, high = 0;
                for (Point p : pad.outline) left = std::min(left, p.x), right = std::max(right, p.x), low = std::min(low, p.y), high = std::max(high, p.y);
                pad.width = right - left;
                pad.height = high - low;
                if (further) further->assign(std::make_move_iterator(outlines.begin() + 1), std::make_move_iterator(outlines.end()));
            }
        }
    }
    // (drill 1 (offset 0.5 0)): the copper stands beside the hole, measured along the sides of the pad. Without a
    // hole the pad is simply there; with one it is the polygon of its corners around the hole.
    if (const Point shift = copperAside(item); shift.x != 0 || shift.y != 0) {
        if (pad.drill > 0) {
            Pad bare = pad;
            bare.offset = {};
            std::vector<Point> corners = padOutlineInFootprint(bare, 0, 0);
            for (Point& p : corners) p = {p.x + shift.x, p.y + shift.y};
            if (corners.size() >= 3) {
                pad.shape = PadShape::Polygon;
                pad.outline = std::move(corners);
                Coord left = 0, right = 0, low = 0, high = 0;
                for (Point p : pad.outline) left = std::min(left, p.x), right = std::max(right, p.x), low = std::min(low, p.y), high = std::max(high, p.y);
                pad.width = right - left, pad.height = high - low;
            }
            if (further) for (std::vector<Point>& part : *further) for (Point& p : part) p = {p.x + shift.x, p.y + shift.y};
        } else if (moves) {
            pad.offset = shiftedPlace(item, pad.offset, placedAt);
        }
    }
}

// `onBack`: a footprint placed on the back of a board; its own side is then the B layers.
// `placedAt`: in a board file, the angle of the footprint there (its pads' angles are those on the board).
// The parts of a pad that do not hang together with it become pads of the same name and net beside it, on each side of the board the pad is on.
void addFurtherParts(Footprint& footprint, const FurtherParts& parts, bool mirrored) {
    for (const auto& [index, outline] : parts) {
        if (index >= footprint.pads.size()) continue;
        Pad part = footprint.pads[index];
        part.outline = outline;
        if (mirrored) for (Point& p : part.outline) p.x = -p.x;
        part.shape = PadShape::Polygon, part.drill = part.drillHeight = 0, part.forms.clear(), part.innerWhereUsed = false;
        Coord left = 0, right = 0, low = 0, high = 0;
        for (Point p : part.outline) left = std::min(left, p.x), right = std::max(right, p.x), low = std::min(low, p.y), high = std::max(high, p.y);
        part.width = right - left, part.height = high - low;
        const bool through = std::exchange(part.type, PadType::Smd) != PadType::Smd;
        if (through) part.noPaste = true;
        footprint.pads.push_back(part);
        if (!through) continue;
        part.opposite = !part.opposite;
        footprint.pads.push_back(part);
    }
}
Footprint footprintFromNode(const Node& root, bool onBack, double placedAt, FurtherParts* further) {
    Footprint footprint;
    FurtherParts own;
    footprint.name = root.value(0);

    for (const Node& item : root.items) {
        if (item.head() != "pad") {
            continue;
        }
        Pad pad;
        pad.name = item.value(0);
        const std::string& type = item.value(1);
        const std::string& shape = item.value(2);

        bool back = false;
        if (const Node* layers = item.child("layers")) {
            for (std::size_t i = 1; i < layers->items.size(); ++i) {
                back = back || layers->items[i].text == "B.Cu";
            }
        }
        if (type == "thru_hole") {
            pad.type = PadType::ThroughHole;
        } else if (type == "np_thru_hole") {
            pad.type = PadType::Mechanical;
        } else {
            pad.type = PadType::Smd;
            // A surface-mount pad on the far side of its own footprint: an edge connector, for one.
            pad.opposite = back != onBack;
        }

        if (const Node* at = item.child("at")) {
            // KiCad's Y axis points down, ctrlEDA's points up.
            pad.offset = {fromMm(at->number(0)), -fromMm(at->number(1))};
            pad.rotation = at->number(2);
        }
        if (const Node* size = item.child("size")) {
            pad.width = fromMm(size->number(0));
            pad.height = fromMm(size->number(1));
        }
        if (const Node* drill = item.child("drill")) {
            // (drill 0.8), or (drill oval 0.8 1.2): a slot 0.8 along the pad's x and 1.2 along its y.
            if (drill->value(0) == "oval") {
                pad.drill = fromMm(drill->number(1));
                pad.drillHeight = fromMm(drill->number(2));
                if (pad.drillHeight <= 0 || pad.drillHeight == pad.drill) pad.drillHeight = 0;
            } else {
                pad.drill = fromMm(drill->number(0));
            }
        }
        if (pad.width <= 0 || pad.height <= 0) {
            continue;
        }
        // The mask and the stencil: the pad's own margins, and none where its layers have no mask or paste
        // (the maker draws the openings on F.Mask and F.Paste, as for solder-mask-defined pads).
        if (const Node* margin = item.child("solder_mask_margin")) pad.maskExpansion = fromMm(margin->number(0));
        if (const Node* margin = item.child("solder_paste_margin")) pad.pasteShrink = -fromMm(margin->number(0));
        pad.innerWhereUsed = pad.type == PadType::ThroughHole && onlyUsedInner(item);
        if (const Node* die = item.child("die_length")) pad.dieLength = std::max<Coord>(0, fromMm(die->number(0)));
        if (const Node* die = item.child("die_delay")) pad.dieDelay = std::max(0.0, die->number(0));
        if (const Node* property = item.child("property")) {
            static const std::map<std::string, PadUse> uses = {{"pad_prop_bga", PadUse::Bga}, {"pad_prop_fiducial_loc", PadUse::FiducialOfPart}, {"pad_prop_fiducial_glob", PadUse::FiducialOfBoard}, {"pad_prop_testpoint", PadUse::TestPoint},
                                                                {"pad_prop_heatsink", PadUse::Heat}, {"pad_prop_castellated", PadUse::Castellated}, {"pad_prop_mechanical", PadUse::Mechanical}, {"pad_prop_pressfit", PadUse::PressFit}};
            const auto use = uses.find(property->value(0));
            if (use != uses.end()) pad.use = use->second;
        }
        if (const Node* layers = item.child("layers")) {
            bool mask = false, paste = false;
            for (std::size_t i = 1; i < layers->items.size(); ++i) {
                const std::string& name = layers->items[i].text;
                mask = mask || name.find(".Mask") != std::string::npos;
                paste = paste || name.find(".Paste") != std::string::npos;
            }
            if (!mask) pad.maskExpansion = -std::max(pad.width, pad.height);
            if (!paste && pad.type == PadType::Smd) pad.noPaste = true;
        }
        const bool shutMask = pad.maskExpansion && *pad.maskExpansion == -std::max(pad.width, pad.height);
        std::vector<std::vector<Point>> parts;
        shapeFromNode(item, shape, pad, placedAt, true, &parts);
        if (shutMask) pad.maskExpansion = -std::max(pad.width, pad.height);   // its shape may be larger than its anchor
        // Its shape on the inner layers and on the far side, where it has another: (padstack (mode front_inner_back)
        // (layer "Inner" (shape circle) (size 1 1)) (layer "B.Cu" ...)), or (mode custom) with a layer each.
        if (const Node* stack = item.child("padstack"); stack && pad.type == PadType::ThroughHole) {
            for (const Node& layer : stack->items) {
                if (!layer.isList || layer.head() != "layer" || !layer.child("size")) continue;
                const std::string& on = layer.value(0);
                int key = 0;
                if (on == "Inner") key = kInnerForms;
                else if (on == "B.Cu") key = kFarForm;
                else if (on.rfind("In", 0) == 0) key = std::atoi(on.c_str() + 2);
                if (key == 0) continue;
                Pad there = pad;
                there.forms.clear(), there.offset = {};
                there.width = fromMm(layer.child("size")->number(0)), there.height = fromMm(layer.child("size")->number(1));
                // The copper beside the hole is said there without a drill round it.
                Node said = layer;
                if (const Node* aside = layer.child("offset")) {
                    Node word, drill;
                    word.text = "drill";
                    drill.isList = true, drill.items = {word, *aside};
                    said.items.push_back(drill);
                }
                shapeFromNode(said, layer.child("shape") ? layer.child("shape")->value(0) : std::string("circle"), there, placedAt, false);
                if (!(formOf(there) == formOf(pad))) pad.forms[key] = formOf(there);
            }
            // In a board the file counts from the front of the board, here a pad counts from the side its part lies on.
            // The numbers of single inner layers are turned round by the reader of the board, which knows how many there are.
            if (onBack && !pad.forms.empty()) {
                const PadForm front = formOf(pad);
                const bool shut = pad.maskExpansion && *pad.maskExpansion == -std::max(pad.width, pad.height);
                const auto far = pad.forms.find(kFarForm);
                setForm(pad, far == pad.forms.end() ? front : far->second);
                pad.forms[kFarForm] = front, pad.forms.emplace(kInnerForms, front);
                for (const int key : {kFarForm, kInnerForms}) if (pad.forms.at(key) == formOf(pad)) pad.forms.erase(key);   // as everywhere else
                if (shut) pad.maskExpansion = -std::max(pad.width, pad.height);
            }
        }
        // A pad without copper - KiCad has them on F.Paste or F.Mask alone, for the windows of a stencil
        // split under a large pad or an opening in the mask - is no pad: it becomes that opening, drawn
        // on its layer, as the maker meant it. Kept as a pad it would be copper.
        if (const Node* layers = item.child("layers"); layers && pad.type != PadType::Mechanical) {
            bool copper = false;
            for (std::size_t i = 1; i < layers->items.size(); ++i) {
                const std::string& name = layers->items[i].text;
                copper = copper || (name.size() >= 3 && name.compare(name.size() - 3, 3, ".Cu") == 0);
            }
            if (!copper) {
                const double minimum = static_cast<double>(std::min(pad.width, pad.height));
                for (std::size_t i = 1; i < layers->items.size(); ++i) {
                    const std::string& name = layers->items[i].text;
                    const bool paste = name.find(".Paste") != std::string::npos, mask = name.find(".Mask") != std::string::npos;
                    if (!paste && !mask) continue;
                    Coord grow = 0;
                    if (paste) {
                        const Node* margin = item.child("solder_paste_margin");
                        const Node* ratio = item.child("solder_paste_margin_ratio");
                        grow = (margin ? fromMm(margin->number(0)) : 0) + toCoord((ratio ? ratio->number(0) : 0.0) * minimum);
                    } else if (const Node* margin = item.child("solder_mask_margin")) {
                        grow = fromMm(margin->number(0));
                    }
                    FootprintGraphic opening;
                    opening.kind = FootprintGraphic::Kind::Polygon;
                    opening.filled = true;
                    opening.points = padOutlineInFootprint(pad, pad.rotation - placedAt, grow);
                    if (opening.points.size() < 3) continue;
                    const std::string sides = name[0] == '*' ? "FB" : name.substr(0, 1);
                    for (char side : sides) {
                        bool back = false;
                        if (!parseDrawLayer(std::string(1, side) + (paste ? ".Paste" : ".Mask"), opening.layer, back)) continue;
                        opening.back = back;
                        footprint.graphics.push_back(opening);
                    }
                }
                continue;
            }
        }
        for (std::vector<Point>& part : parts) own.emplace_back(footprint.pads.size(), std::move(part));
        footprint.pads.push_back(pad);
    }
    readFootprintGraphics(root, footprint);
    readFootprintCopper(root, footprint, onBack, placedAt);
    if (const Node* margin = root.child("solder_mask_margin")) footprint.maskExpansion = fromMm(margin->number(0));
    if (const Node* margin = root.child("solder_paste_margin")) footprint.pasteShrink = -fromMm(margin->number(0));
    for (const Node& item : root.items) {
        if (item.head() == "net_tie_pad_groups") {
            // (net_tie_pad_groups "1, 2" "3, 4"): each text is a group.
            for (std::size_t i = 1; i < item.items.size(); ++i) {
                for (const std::vector<std::string>& group : netTiesFrom(item.items[i].text)) footprint.netTies.push_back(group);
            }
        }
        if (item.head() == "duplicate_pad_numbers_are_jumpers") footprint.sameNamesJoined = item.value(0) == "yes";
        if (item.head() == "jumper_pad_groups") footprint.jumpers = jumperGroups(item);
        if (item.head() == "component_classes") {
            for (const Node& one : item.items) if (one.head() == "class") footprint.partClasses.insert(one.value(0));
        }
        if (item.head() == "attr") {
            footprint.maskBridges = std::any_of(item.items.begin(), item.items.end(), [](const Node& n) { return !n.isList && n.text == "allow_soldermask_bridges"; });
            for (const Node& word : item.items) {
                if (word.isList) continue;
                if (word.text == "smd") footprint.mounting = Mounting::Surface;
                if (word.text == "through_hole") footprint.mounting = Mounting::ThroughHole;
            }
        }
    }
    // The paste opening made smaller by a part of the pad's size: worked out for each pad.
    const Node* everyRatio = root.child("solder_paste_margin_ratio");
    if (!everyRatio) everyRatio = root.child("solder_paste_ratio");
    std::size_t at = 0;
    for (const Node& item : root.items) {
        if (item.head() != "pad" || at >= footprint.pads.size() || footprint.pads[at].name != item.value(0)) continue;
        Pad& pad = footprint.pads[at++];
        // The clearance and the way to the pours, of the pad or of all pads of the footprint: 0 none, 1 thermal, 2 solid, 3 thermal for holes.
        const Node* gap = item.child("clearance") ? item.child("clearance") : root.child("clearance");
        if (gap && gap->number(0) > 0) pad.clearance = fromMm(gap->number(0));
        const Node* pour = item.child("zone_connect") ? item.child("zone_connect") : root.child("zone_connect");
        if (pour) {
            const int how = static_cast<int>(pour->number(0));
            pad.pour = how == 0 ? PadConnection::None : how == 2 || (how == 3 && pad.type != PadType::ThroughHole) ? PadConnection::Solid : PadConnection::Thermal;
        }
        const Node* ratio = item.child("solder_paste_margin_ratio") ? item.child("solder_paste_margin_ratio") : everyRatio;
        if (!ratio || ratio->number(0) == 0 || pad.noPaste) continue;
        const Coord shrink = pad.pasteShrink ? *pad.pasteShrink : footprint.pasteShrink.value_or(0);
        pad.pasteShrink = shrink - toCoord(ratio->number(0) * static_cast<double>(std::min(pad.width, pad.height)));
    }
    if (further) *further = std::move(own);
    else addFurtherParts(footprint, own, false);
    return footprint;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The names people give the same bill-of-materials field.
std::string fieldName(const std::string& name) {
    const std::string key = lower(name);
    if (key == "mpn" || key == "mfr part" || key == "manufacturer part number" || key == "part number") return "mpn";
    if (key == "manufacturer" || key == "mfr" || key == "mfg") return "manufacturer";
    if (key == "supplier" || key == "vendor" || key == "distributor") return "supplier";
    if (key == "supplier_pn" || key == "supplier pn" || key == "supplier part number" || key == "lcsc" ||
        key == "lcsc part" || key == "sku") return "supplier_pn";
    return key;
}

}  // namespace

Netlist readKicadNetlist(const std::string& text) {
    const Node root = Parser(text).parse("netlist");
    if (root.head() != "export") {
        throw std::runtime_error("This is not a KiCad netlist");
    }
    Netlist netlist;
    if (const Node* components = root.child("components")) {
        for (const Node& comp : components->items) {
            if (comp.head() != "comp") {
                continue;
            }
            NetlistComponent component;
            if (const Node* ref = comp.child("ref")) component.reference = ref->value(0);
            if (const Node* value = comp.child("value")) component.value = value->value(0);
            if (const Node* footprint = comp.child("footprint")) {
                const std::string& full = footprint->value(0);
                component.footprint = full.substr(full.find(':') == std::string::npos ? 0 : full.find(':') + 1);
            }
            // (property (name "MPN") (value "...")) and, in older files,
            // (fields (field (name "MPN") "...")).
            for (const Node& item : comp.items) {
                if (item.head() != "property") {
                    continue;
                }
                const Node* name = item.child("name");
                const Node* value = item.child("value");
                if (!name) {
                    continue;
                }
                const std::string key = lower(name->value(0));
                if (key == "dnp") {
                    component.doNotPlace = true;
                } else if (value && !value->value(0).empty() && key != "sheetname" && key != "sheetfile" &&
                           key != "exclude_from_bom" && key != "exclude_from_board") {
                    component.fields[fieldName(name->value(0))] = value->value(0);
                }
            }
            if (const Node* fields = comp.child("fields")) {
                for (const Node& field : fields->items) {
                    const Node* name = field.child("name");
                    if (field.head() == "field" && name && !field.items.back().isList && !field.items.back().text.empty()) {
                        component.fields[fieldName(name->value(0))] = field.items.back().text;
                    }
                }
            }
            if (!component.reference.empty()) {
                netlist.components.push_back(component);
            }
        }
    }
    if (const Node* nets = root.child("nets")) {
        for (const Node& item : nets->items) {
            if (item.head() != "net") {
                continue;
            }
            NetlistNet net;
            if (const Node* name = item.child("name")) net.name = name->value(0);
            for (const Node& node : item.items) {
                const Node* ref = node.child("ref");
                const Node* pin = node.child("pin");
                if (node.head() == "node" && ref && pin) {
                    net.pins.emplace_back(ref->value(0), pin->value(0));
                }
            }
            if (!net.name.empty()) {
                netlist.nets.push_back(net);
            }
        }
    }
    return netlist;
}

SchematicUpdateReport updateSchematicFromBoard(Board& board, const std::map<std::string, Footprint>& library) {
    SchematicUpdateReport report;
    // Every part of the schematic, on whatever sheet; the units of one part share a reference.
    std::map<std::string, std::vector<SchSymbol*>> parts;
    const std::function<void(Schematic&)> gather = [&](Schematic& sheet) {
        for (SchSymbol& symbol : sheet.symbols) {
            if (!symbol.reference.empty() && symbol.reference.front() != '#' && !symbol.symbol.power) parts[symbol.reference].push_back(&symbol);
        }
        for (Schematic& child : sheet.children) gather(child);
    };
    gather(board.schematic);
    std::map<std::string, const Footprint*> placed;
    for (const Footprint& footprint : board.footprints) placed[footprint.reference] = &footprint;

    // References changed on the board: a part of the board the schematic does not know, and exactly one
    // part of the schematic that is not on the board and has the same value and footprint.
    std::map<std::string, std::string> pinNets;  // reference and pin of the schematic -> the name of its net; made when needed
    for (const Footprint& footprint : board.footprints) {
        if (parts.count(footprint.reference)) continue;
        std::string from;
        int candidates = 0;
        for (const auto& [reference, symbols] : parts) {
            if (!placed.count(reference) && symbols.front()->value == footprint.value && symbols.front()->footprint == footprint.name) {
                from = reference;
                ++candidates;
            }
        }
        int twins = 0;  // other unknown parts of the board that look the same: then nothing is sure
        for (const Footprint& other : board.footprints) {
            twins += !parts.count(other.reference) && other.value == footprint.value && other.name == footprint.name;
        }
        if (candidates > 1 || twins > 1) {
            // Several look the same: the one whose pins are on the nets the pads of this part are on.
            if (pinNets.empty()) {
                for (const SchNet& net : findSchematicNets(board.schematic).nets) {
                    for (const auto& [reference, pin] : net.pins) pinNets[reference + "\n" + pin] = net.name;
                }
            }
            std::string fits;
            int fitting = 0;
            for (const auto& [reference, symbols] : parts) {
                if (placed.count(reference) || symbols.front()->value != footprint.value || symbols.front()->footprint != footprint.name) continue;
                int same = 0;
                bool other = false;
                for (const Pad& pad : footprint.pads) {
                    if (pad.net <= 0 || pad.name.empty()) continue;
                    const auto on = pinNets.find(reference + "\n" + pad.name);
                    if (on != pinNets.end() && on->second == board.nets[static_cast<std::size_t>(pad.net)].name) ++same;
                    else other = true;
                }
                if (same > 0 && !other) {
                    fits = reference;
                    ++fitting;
                }
            }
            if (fitting == 1) {
                from = fits;
                candidates = twins = 1;
            }
        }
        if (candidates == 1 && twins == 1) {
            for (SchSymbol* symbol : parts[from]) symbol->reference = footprint.reference;
            parts[footprint.reference] = parts[from];
            parts.erase(from);
            report.references.push_back(from + " -> " + footprint.reference);
        } else {
            report.unknown.push_back(footprint.reference);
        }
    }
    for (const Footprint& footprint : board.footprints) {
        const auto found = parts.find(footprint.reference);
        if (found == parts.end()) continue;
        const SchSymbol& first = *found->second.front();
        if (first.value != footprint.value) {
            report.values.push_back(footprint.reference + ": value " + first.value + " -> " + footprint.value);
        }
        if (first.footprint != footprint.name && !footprint.name.empty()) {
            report.footprints.push_back(footprint.reference + ": footprint " + first.footprint + " -> " + footprint.name);
        }
        // What the footprint says of itself (its licence, where it comes from) was not said of this part on the board.
        const auto drawn = library.find(footprint.name);
        const auto ofLibrary = [&](const std::string& name, const std::string& value) {
            if (name == "license" || name == "source" || name == "keywords") return true;
            if (drawn == library.end()) return false;
            const auto same = drawn->second.fields.find(name);
            return same != drawn->second.fields.end() && same->second == value;
        };
        // Fields set or changed on the board. One the schematic gave and the board no longer has was deleted there;
        // one the board never had was added to the schematic since, and stays.
        for (const auto& [name, value] : footprint.fields) {
            if (ofLibrary(name, value)) continue;
            const auto had = first.fields.find(name);
            if (had == first.fields.end() ? !value.empty() : had->second != value) {
                report.fields.push_back(footprint.reference + ": " + name + " -> " + value);
            }
        }
        std::vector<std::string> deleted;
        for (const std::string& name : footprint.schematicFields) {
            if (footprint.fields.count(name) || name == "license" || name == "source" || name == "keywords") continue;
            if (std::none_of(found->second.begin(), found->second.end(), [&](const SchSymbol* symbol) { return symbol->fields.count(name) > 0; })) continue;
            deleted.push_back(name);
            report.fields.push_back(footprint.reference + ": " + name + " deleted");
        }
        if (first.doNotPlace != footprint.doNotPlace) {
            report.fields.push_back(footprint.reference + (footprint.doNotPlace ? ": not placed" : ": placed"));
        }
        for (SchSymbol* symbol : found->second) {
            symbol->value = footprint.value;
            if (!footprint.name.empty()) symbol->footprint = footprint.name;
            for (const auto& [name, value] : footprint.fields) {
                if (!ofLibrary(name, value) && (!value.empty() || symbol->fields.count(name))) symbol->fields[name] = value;
            }
            for (const std::string& name : deleted) symbol->fields.erase(name);
            symbol->doNotPlace = footprint.doNotPlace;
        }
    }
    for (Footprint& footprint : board.footprints) {
        const auto found = parts.find(footprint.reference);
        if (found == parts.end()) continue;
        footprint.schematicFields.clear();
        for (const auto& [name, value] : found->second.front()->fields) {
            if (footprint.fields.count(name)) footprint.schematicFields.insert(name);
        }
    }
    return report;
}

namespace {

// Tracks, vias and pours follow their pads to the net these have now: with a net renamed in the schematic (or a part
// numbered anew, by which nets without a name are called) they would otherwise stay on the old one and short the new.
class CopperFollows {
public:
    CopperFollows(const Board& board, const Netlist& netlist) {
        for (const NetlistComponent& component : netlist.components) m_parts.insert(component.reference);
        for (const NetlistNet& net : netlist.nets) {
            for (const auto& pin : net.pins) m_wanted[pin] = net.name;
        }
        // Where every net of the board goes: the names its pads have after.
        bool moved = false;
        m_nets.resize(board.nets.size());
        for (const Footprint& footprint : board.footprints) {
            for (const Pad& pad : footprint.pads) {
                if (pad.net <= 0) continue;
                const std::string name = after(board, footprint, pad);
                if (!name.empty()) m_nets[static_cast<std::size_t>(pad.net)].insert(name);
                moved = moved || (!name.empty() && name != board.nets[static_cast<std::size_t>(pad.net)].name);
            }
        }
        if (moved && (!board.tracks.empty() || !board.vias.empty())) m_copper = findConnectivity(board);
        for (std::size_t i = 0; i < m_copper.items.size(); ++i) {
            const CopperItem& item = m_copper.items[i];
            if (item.kind != CopperItem::Kind::Pad || item.wall || item.more || item.net <= 0) continue;
            const Footprint& footprint = board.footprints[static_cast<std::size_t>(item.index)];
            const std::string name = after(board, footprint, footprint.pads[static_cast<std::size_t>(item.padIndex)]);
            if (!name.empty()) m_groups[m_copper.group[i]].insert(name);
        }
        m_moved = moved;
    }

    // After the pads have their nets. How many tracks and vias went with them.
    int follow(Board& board) const {
        if (!m_moved) return 0;
        int count = 0;
        // The one net all pads of a net went to, or the net itself when they went to several or to none.
        std::vector<int> whole(m_nets.size());
        for (std::size_t net = 0; net < m_nets.size(); ++net) {
            whole[net] = m_nets[net].size() == 1 ? board.addNet(*m_nets[net].begin()) : static_cast<int>(net);
        }
        std::vector<char> done(board.tracks.size() + board.vias.size());
        for (std::size_t i = 0; i < m_copper.items.size(); ++i) {
            const CopperItem& item = m_copper.items[i];
            const bool track = item.kind == CopperItem::Kind::Track;
            if ((!track && item.kind != CopperItem::Kind::Via) || item.net <= 0) continue;
            const std::size_t index = static_cast<std::size_t>(item.index), mark = track ? index : board.tracks.size() + index;
            if (done[mark]) continue;
            done[mark] = 1;
            const auto group = m_groups.find(m_copper.group[i]);
            // Copper that joins pads now on different nets stays: the rule check shows it, and only the user knows which end is wrong.
            const int to = group == m_groups.end() ? whole[static_cast<std::size_t>(item.net)]
                           : group->second.size() == 1 ? board.addNet(*group->second.begin()) : item.net;
            int& net = track ? board.tracks[index].net : board.vias[index].net;
            if (net == to) continue;
            net = to;
            ++count;
        }
        for (Zone& zone : board.zones) {
            if (zone.net > 0 && static_cast<std::size_t>(zone.net) < whole.size()) zone.net = whole[static_cast<std::size_t>(zone.net)];
        }
        // What was said of the net by its name goes along when the old name is no more.
        for (std::size_t net = 1; net < whole.size(); ++net) {
            const std::size_t to = static_cast<std::size_t>(whole[net]);
            if (to == net) continue;
            if (board.nets[to].trackWidth == 0) board.nets[to].trackWidth = board.nets[net].trackWidth;
            const std::string from = board.nets[net].name, name = board.nets[to].name;
            const auto rename = [&](std::vector<std::string>& names) {
                const auto old = std::find(names.begin(), names.end(), from);
                if (old == names.end()) return;
                if (std::find(names.begin(), names.end(), name) == names.end()) *old = name;
                else names.erase(old);
            };
            for (NetClass& one : board.rules.classes) rename(one.patterns);
            for (auto& one : board.lengthGroups) rename(one.nets);
        }
        return count;
    }

private:
    std::string after(const Board& board, const Footprint& footprint, const Pad& pad) const {
        if (!m_parts.count(footprint.reference)) return board.nets[static_cast<std::size_t>(pad.net)].name;
        const auto wanted = m_wanted.find({footprint.reference, pad.name});
        return wanted == m_wanted.end() ? std::string() : wanted->second;
    }
    std::set<std::string> m_parts;
    std::map<std::pair<std::string, std::string>, std::string> m_wanted;
    std::vector<std::set<std::string>> m_nets;
    std::map<int, std::set<std::string>> m_groups;
    Connectivity m_copper;
    bool m_moved = false;
};

}  // namespace

NetlistReport applyNetlist(Board& board, const Netlist& netlist, const std::map<std::string, Footprint>& library) {
    NetlistReport report;
    const CopperFollows copper(board, netlist);

    // New parts are parked in rows below the board (or below the origin).
    Coord left = 0, bottom = 0, right = fromMm(100);
    if (!board.outline.empty()) {
        left = right = board.outline[0].x;
        bottom = board.outline[0].y;
        for (Point p : board.outline) {
            left = std::min(left, p.x);
            right = std::max(right, p.x);
            bottom = std::min(bottom, p.y);
        }
    }
    const Coord gap = fromMm(2);
    Coord cursorX = left;
    Coord rowTop = bottom - fromMm(5);
    Coord rowHeight = 0;

    std::map<std::string, bool> inNetlist;
    for (const NetlistComponent& component : netlist.components) {
        inNetlist[component.reference] = true;
        int index = board.findFootprint(component.reference);
        if (index < 0) {
            const auto found = library.find(component.footprint);
            if (found == library.end()) {
                report.missing.push_back(component.reference + ": footprint " +
                                         (component.footprint.empty() ? "(none)" : component.footprint) +
                                         " is not in the library");
                continue;
            }
            Footprint footprint = found->second;
            footprint.reference = component.reference;
            // The box around the pads decides how much room the part takes.
            Coord minX = 0, maxX = 0, minY = 0, maxY = 0;
            for (const Pad& pad : footprint.pads) {
                const Coord reach = std::max(pad.width, pad.height) / 2;
                minX = std::min(minX, pad.offset.x - reach);
                maxX = std::max(maxX, pad.offset.x + reach);
                minY = std::min(minY, pad.offset.y - reach);
                maxY = std::max(maxY, pad.offset.y + reach);
            }
            if (cursorX > left && cursorX + (maxX - minX) > right) {
                cursorX = left;
                rowTop -= rowHeight + gap;
                rowHeight = 0;
            }
            footprint.position = {cursorX - minX, rowTop - maxY};
            cursorX += (maxX - minX) + gap;
            rowHeight = std::max(rowHeight, maxY - minY);
            board.footprints.push_back(footprint);
            index = static_cast<int>(board.footprints.size()) - 1;
            report.added.push_back(component.reference);
        } else {
            report.updated.push_back(component.reference);
            // Another footprint in the schematic: it takes the place of the one that is there.
            Footprint& there = board.footprints[static_cast<std::size_t>(index)];
            if (!component.footprint.empty() && component.footprint != there.name) {
                if (const auto found = library.find(component.footprint); found == library.end()) {
                    report.missing.push_back(component.reference + ": footprint " + component.footprint + " is not in the library");
                } else {
                    Footprint fresh = found->second;
                    fresh.reference = there.reference;
                    fresh.position = there.position;
                    fresh.rotation = there.rotation;
                    fresh.side = there.side;
                    fresh.locked = there.locked;
                    fresh.group = there.group;
                    report.replaced.push_back(component.reference + ": " + there.name + " -> " + component.footprint);
                    there = std::move(fresh);
                }
            }
        }
        Footprint& footprint = board.footprints[index];
        footprint.value = component.value;
        footprint.doNotPlace = component.doNotPlace;
        footprint.partClasses = component.partClasses;
        for (const std::string& key : footprint.schematicFields) {
            if (component.fields.count(key)) continue;
            footprint.fields.erase(key);
            // What the footprint has of its own shows again.
            const auto drawn = library.find(footprint.name);
            if (drawn == library.end()) continue;
            if (const auto own = drawn->second.fields.find(key); own != drawn->second.fields.end()) footprint.fields[key] = own->second;
        }
        footprint.schematicFields.clear();
        for (const auto& [key, value] : component.fields) {
            footprint.fields[key] = value;
            footprint.schematicFields.insert(key);
        }
        // The netlist decides the nets of this part.
        for (Pad& pad : footprint.pads) {
            pad.net = 0;
        }
    }

    for (const NetlistNet& net : netlist.nets) {
        bool used = false;
        for (const auto& [reference, pin] : net.pins) {
            const int index = board.findFootprint(reference);
            if (index < 0) {
                continue;  // reported as missing above
            }
            bool found = false;
            for (Pad& pad : board.footprints[index].pads) {
                if (pad.name == pin) {
                    if (!used) {
                        used = true;
                        ++report.nets;
                    }
                    pad.net = board.addNet(net.name);
                    found = true;
                }
            }
            if (!found) {
                report.unknownPins.push_back(reference + "." + pin);
            }
        }
    }

    for (const NetlistNet& net : netlist.nets) {
        if (const int index = board.findNet(net.name); index > 0) board.nets[static_cast<std::size_t>(index)].netClass = net.netClass;
    }
    report.copper = copper.follow(board);

    for (const Footprint& footprint : board.footprints) {
        if (!inNetlist.count(footprint.reference)) {
            report.notInNetlist.push_back(footprint.reference);
        }
    }
    return report;
}

namespace {

// Parameters every program knows get one name; the rest keep the name the
// library gives them ("L (uH)", "Series").
std::string symbolFieldName(const std::string& name) {
    const std::string key = lower(name);
    if (key == "datasheet") return "datasheet";
    if (key == "description" || key == "ki_description") return "description";
    if (key == "ki_keywords" || key == "keywords") return "keywords";
    const std::string known = fieldName(name);
    if (known == "mpn" || known == "manufacturer" || known == "supplier" || known == "supplier_pn") {
        return known;
    }
    return name;
}

// Adds the drawing and the pins found directly inside `node` to the symbol.


// How a line of a schematic is drawn: (stroke (width 0.5) (type dash) (color 255 0 0 1)). What KiCad leaves to its
// defaults stays with the settings here; a line of a symbol of the usual 10 mils is such a one too.
void readLook(const Node& item, Coord& width, std::string& colour, SymbolGraphic::Stroke& stroke) {
    const Node* look = item.child("stroke");
    if (!look) return;
    if (const Node* wide = look->child("width"); wide && wide->number(0) > 0 && wide->number(0) < 100) {
        width = fromMm(wide->number(0));
        if (width == fromMm(0.254)) width = 0;
    }
    if (const Node* type = look->child("type")) {
        const std::string name = type->value(0);
        if (name == "dot") stroke = SymbolGraphic::Stroke::Dotted;
        else if (name.rfind("dash", 0) == 0) stroke = SymbolGraphic::Stroke::Dashed;
        else if (name == "solid") stroke = SymbolGraphic::Stroke::Solid;
    }
    if (const Node* paint = look->child("color"); paint && paint->number(3) > 0) {
        char written[8];
        std::snprintf(written, sizeof written, "#%02x%02x%02x", std::clamp(static_cast<int>(paint->number(0)), 0, 255), std::clamp(static_cast<int>(paint->number(1)), 0, 255),
                      std::clamp(static_cast<int>(paint->number(2)), 0, 255));
        colour = written;
    }
}

// KiCad gives the height of the capital letters; here the size is that of the font, whose capitals are three quarters of it.
constexpr double kKicadLetters = 4.0 / 3.0;

// The size and the weight of a note.
void noteFont(core::SchText& note, const Node* effects) {
    const Node* font = effects ? effects->child("font") : nullptr;
    if (!font) return;
    if (const Node* size = font->child("size")) note.size = fromMm(size->number(0) * kKicadLetters);
    // Older files write a bare "bold", newer ones "(bold yes)".
    const auto said = [&](const char* word) {
        if (const Node* node = font->child(word)) return node->items.size() < 2 || node->value(0) != "no";
        return std::any_of(font->items.begin(), font->items.end(), [&](const Node& n) { return !n.isList && n.text == word; });
    };
    note.bold = said("bold");
    note.italic = said("italic");
}

// KiCad's place of a note is its middle, or the side it is justified to; here it is the start of its first line.
Point noteStart(const SchText& note, const Node* effects) {
    bool left = false, right = false, top = false, bottom = false;
    if (const Node* justify = effects ? effects->child("justify") : nullptr) {
        for (std::size_t n = 0; n + 1 < justify->items.size(); ++n) {
            left = left || justify->value(n) == "left", right = right || justify->value(n) == "right";
            top = top || justify->value(n) == "top", bottom = bottom || justify->value(n) == "bottom";
        }
    }
    double wide = 0;
    const std::vector<std::string> lines = core::linesOf(note.text);
    for (const std::string& line : lines) wide = std::max(wide, core::emText(line, core::strokeFace()).width);
    const double size = static_cast<double>(note.size), rest = core::kLineSpacing * static_cast<double>(lines.size() - 1);
    const double back = left ? 0 : right ? wide * size : wide * size / 2;                                   // along the line
    const double up = bottom ? rest * size : top ? -0.75 * size : (rest - 0.75) * size / 2;                 // over the place
    if (note.rotation == 90) return {note.at.x - static_cast<Coord>(up), note.at.y - static_cast<Coord>(back)};
    return {note.at.x - static_cast<Coord>(back), note.at.y + static_cast<Coord>(up)};
}

// A text broken into lines no wider than `wide` millimetres, at its spaces.
std::string brokenAt(const std::string& text, double size, double wide) {
    if (wide <= size) return text;
    std::string result;
    for (const std::string& line : core::linesOf(text)) {
        if (!result.empty()) result += '\n';
        std::string row;
        std::istringstream words(line);
        for (std::string word; words >> word;) {
            const std::string longer = row.empty() ? word : row + " " + word;
            if (!row.empty() && core::emText(longer, core::strokeFace()).width * size > wide) {
                result += row + '\n';
                row = word;
            } else {
                row = longer;
            }
        }
        result += row;
    }
    return result;
}

void readSymbolBody(const Node& node, SymbolDef& symbol, int unit = 0) {
    const std::size_t pinsBefore = symbol.pins.size(), graphicsBefore = symbol.graphics.size();
    const auto xy = [](const Node& n, std::size_t first = 0) {
        return Point{fromMm(n.number(first)), fromMm(n.number(first + 1))};
    };
    std::size_t looked = graphicsBefore;
    for (const Node& item : node.items) {
        const std::string& kind = item.head();
        const Node* fill = item.child("fill");
        // "outline" fills a shape with the line colour. "background" is the
        // pale inside of a symbol body, which every body gets here anyway.
        const bool filled = fill && fill->child("type") && fill->child("type")->value(0) == "outline";
        if (kind == "rectangle" && item.child("start") && item.child("end")) {
            symbol.graphics.push_back({SymbolGraphic::Kind::Rect, xy(*item.child("start")), xy(*item.child("end")), 0, filled});
        } else if (kind == "circle" && item.child("center") && item.child("radius")) {
            symbol.graphics.push_back({SymbolGraphic::Kind::Circle, xy(*item.child("center")), {},
                                       fromMm(item.child("radius")->number(0)), filled});
        } else if (kind == "polyline" && item.child("pts")) {
            std::vector<Point> points;
            for (const Node& point : item.child("pts")->items) {
                if (point.head() == "xy") {
                    points.push_back(xy(point));
                }
            }
            // A polyline that comes back to its start, or that is filled, is a shape: kept as a polygon.
            const bool closed = points.size() >= 4 && points.front() == points.back();
            if (closed || (filled && points.size() >= 3)) {
                if (closed) points.pop_back();
                SymbolGraphic shape;
                shape.kind = SymbolGraphic::Kind::Polygon;
                shape.filled = filled;
                shape.a = points.front();
                shape.points = std::move(points);
                symbol.graphics.push_back(std::move(shape));
            } else {
                for (std::size_t i = 1; i < points.size(); ++i) {
                    symbol.graphics.push_back({SymbolGraphic::Kind::Line, points[i - 1], points[i], 0, false});
                }
            }
        } else if (kind == "arc" && item.child("start") && item.child("mid") && item.child("end")) {
            // An arc through three points: kept as an arc.
            const Point from = xy(*item.child("start")), to = xy(*item.child("end"));
            const Coord bow = arcBow(from, to, xy(*item.child("mid")));
            if (!(from == to) && bow != 0) symbol.graphics.push_back({SymbolGraphic::Kind::Arc, from, to, bow, false});
        } else if (kind == "text" && item.child("at") && static_cast<int>(std::lround(std::abs(item.child("at")->number(2)))) % 1800 == 0 && !item.value(0).empty() && !isHidden(item)) {
            // Words inside the body. (Those written upwards are left out: here such a text is always level.)
            SymbolGraphic words;
            words.kind = SymbolGraphic::Kind::Text;
            words.a = xy(*item.child("at"));
            words.text = item.value(0);
            words.radius = fromMm(1.27 * 4 / 3);
            if (const Node* font = item.child("effects") ? item.child("effects")->child("font") : nullptr; font && font->child("size")) {
                words.radius = fromMm(std::clamp(font->child("size")->number(0), 0.1, 50.0) * 4 / 3);
            }
            symbol.graphics.push_back(std::move(words));
        } else if (kind == "pin") {
            SymbolPin pin;
            pin.type = pinTypeFromName(item.value(0));   // (pin input line ...): the first word is the electrical type
            if (const Node* at = item.child("at")) {
                pin.at = xy(*at);
                pin.angle = ((static_cast<int>(at->number(2)) % 360) + 360) % 360;
            }
            if (const Node* length = item.child("length")) pin.length = fromMm(length->number(0));
            if (const Node* name = item.child("name")) pin.name = name->value(0) == "~" ? "" : name->value(0);
            if (const Node* number = item.child("number")) pin.number = number->value(0);
            // Older files write a bare "hide", newer ones "(hide yes)".
            const Node* hide = item.child("hide");
            pin.hidden = (hide && hide->value(0) != "no") ||
                         std::any_of(item.items.begin(), item.items.end(), [](const Node& n) { return !n.isList && n.text == "hide"; });
            symbol.pins.push_back(pin);
        }
        for (; looked < symbol.graphics.size(); ++looked) {
            SymbolGraphic& drawn = symbol.graphics[looked];
            readLook(item, drawn.width, drawn.colour, drawn.stroke);
            if (drawn.stroke == SymbolGraphic::Stroke::Solid) drawn.stroke = SymbolGraphic::Stroke::Default;   // as every line of a symbol
        }
    }
    for (std::size_t i = pinsBefore; i < symbol.pins.size(); ++i) symbol.pins[i].unit = unit;
    for (std::size_t i = graphicsBefore; i < symbol.graphics.size(); ++i) symbol.graphics[i].unit = unit;
}

}  // namespace

namespace {
std::vector<SymbolDef> symbolsFromNode(const Node& root);
}

std::vector<SymbolDef> importKicadSymbols(const std::string& text) {
    const Node root = Parser(text).parse("symbol library");
    if (root.head() != "kicad_symbol_lib") {
        throw std::runtime_error("This is not a KiCad symbol library");
    }
    return symbolsFromNode(root);
}

namespace {

// The symbols written directly inside `root`: a symbol library, or the (lib_symbols) of a schematic.
std::vector<SymbolDef> symbolsFromNode(const Node& root) {
    std::vector<SymbolDef> symbols;
    std::map<std::string, std::size_t> byName;
    std::vector<std::pair<std::size_t, std::string>> derived;  // symbol index, name of its parent
    for (const Node& item : root.items) {
        if (item.head() != "symbol") {
            continue;
        }
        SymbolDef symbol;
        symbol.name = item.value(0);
        symbol.power = item.child("power") != nullptr;
        symbol.localPower = symbol.power && item.child("power")->value(0) == "local";
        if (const Node* same = item.child("duplicate_pin_numbers_are_jumpers")) symbol.sameNumbersJoined = same->value(0) == "yes";
        if (const Node* groups = item.child("jumper_pin_groups")) symbol.jumpers = jumperGroups(*groups);
        // (pin_names hide), (pin_names (offset 0) hide), (pin_names (hide yes)); the same for the numbers.
        const auto hidden = [&](const char* what) {
            const Node* node = item.child(what);
            if (!node) return false;
            for (const Node& word : node->items) {
                if (!word.isList && word.text == "hide") return true;
                if (word.isList && word.head() == "hide" && word.value(0) != "no") return true;
            }
            return false;
        };
        symbol.hidePinNames = hidden("pin_names");
        symbol.hidePinNumbers = hidden("pin_numbers");
        // (pin_names (offset 1.016)): how far inside the body the names start. With 0 the names stand
        // outside, above the pins.
        if (const Node* names = item.child("pin_names")) {
            if (const Node* offset = names->child("offset")) {
                const double mm = offset->number(0);
                if (mm >= 0 && mm < 20) symbol.pinNameOffset = fromMm(mm);
            }
        }
        for (const Node& property : item.items) {
            if (property.head() != "property") {
                continue;
            }
            const std::string& key = property.value(0);
            const std::string& content = property.value(1);
            if (key == "Reference") {
                symbol.prefix = content;
            } else if (key == "Footprint") {
                symbol.footprint = content.substr(content.find(':') == std::string::npos ? 0 : content.find(':') + 1);
            } else if (key == "Value") {
                symbol.value = content;
            } else if (key == "ki_fp_filters" || key == "ki_locked" || content.empty() || content == "~" || content == "-" ||
                       content == "\xE2\x80\x93") {
                // Not a parameter of the part, or no value given.
            } else {
                symbol.fields[symbolFieldName(key)] = content;
            }
        }
        // The drawing sits in nested symbols named "<name>_<unit>_<style>".
        // Unit 0 is what all units share; of the two ways to draw a unit (style 2 is the
        // De Morgan form) the usual one is taken.
        readSymbolBody(item, symbol);
        for (const Node& part : item.items) {
            if (part.head() != "symbol") {
                continue;
            }
            int unit = 0, style = 1;
            const std::string& nested = part.value(0);
            const std::size_t last = nested.rfind('_');
            const std::size_t before = last == std::string::npos || last == 0 ? std::string::npos : nested.rfind('_', last - 1);
            if (before != std::string::npos) {
                try {
                    unit = std::stoi(nested.substr(before + 1, last - before - 1));
                    style = std::stoi(nested.substr(last + 1));
                } catch (const std::exception&) {
                    unit = 0, style = 1;
                }
            }
            if (style > 1) {
                continue;
            }
            readSymbolBody(part, symbol, unit);
            symbol.units = std::max(symbol.units, unit);
        }
        if (symbol.units <= 1) {
            // One unit only: nothing to tell apart.
            for (SymbolPin& pin : symbol.pins) pin.unit = 0;
            for (SymbolGraphic& graphic : symbol.graphics) graphic.unit = 0;
        }
        if (const Node* parent = item.child("extends")) {
            derived.emplace_back(symbols.size(), parent->value(0));
        }
        byName[symbol.name] = symbols.size();
        symbols.push_back(symbol);
    }
    // A derived symbol has its parent's drawing and pins.
    for (const auto& [index, parent] : derived) {
        const auto found = byName.find(parent);
        if (found != byName.end()) {
            symbols[index].pins = symbols[found->second].pins;
            symbols[index].graphics = symbols[found->second].graphics;
            symbols[index].units = symbols[found->second].units;
            symbols[index].jumpers = symbols[found->second].jumpers;
            symbols[index].sameNumbersJoined = symbols[found->second].sameNumbersJoined;
            if (symbols[index].footprint.empty()) {
                symbols[index].footprint = symbols[found->second].footprint;
            }
        }
    }
    return symbols;
}

}  // namespace

std::vector<SymbolDef> importKicadSymbolFolder(const std::vector<std::string>& texts) {
    std::string body = "(kicad_symbol_lib\n";
    for (const std::string& text : texts) {
        const std::size_t first = text.find("(symbol ");
        const std::size_t last = text.rfind(')');
        if (first != std::string::npos && last != std::string::npos && last > first) body += text.substr(first, last - first) + "\n";
    }
    return importKicadSymbols(body + ")\n");
}

std::string kicadFieldName(const std::string& name) { return symbolFieldName(name); }

std::string writeKicadNetlist(const Netlist& netlist, const std::string& source) {
    const auto quoted = [](const std::string& text) {
        std::string made = "\"";
        for (char c : text) made += c == '"' || c == '\\' ? std::string("\\") + c : c == '\n' ? std::string("\\n") : std::string(1, c);
        return made + "\"";
    };
    std::ostringstream out;
    out << "(export (version \"E\")\n  (design (source " << quoted(source) << ") (tool \"ctrlEDA\"))\n  (components";
    for (const NetlistComponent& part : netlist.components) {
        out << "\n    (comp (ref " << quoted(part.reference) << ") (value " << quoted(part.value) << ") (footprint " << quoted(part.footprint) << ")";
        if (!part.fields.empty()) {
            out << "\n      (fields";
            for (const auto& [name, value] : part.fields) out << " (field (name " << quoted(name) << ") " << quoted(value) << ")";
            out << ")";
        }
        if (part.doNotPlace) out << "\n      (property (name \"dnp\"))";
        out << ")";
    }
    out << ")\n  (nets";
    int code = 0;
    for (const NetlistNet& net : netlist.nets) {
        out << "\n    (net (code \"" << ++code << "\") (name " << quoted(net.name) << ")";
        if (!net.netClass.empty()) out << " (class " << quoted(net.netClass) << ")";
        for (const auto& [reference, pin] : net.pins) out << "\n      (node (ref " << quoted(reference) << ") (pin " << quoted(pin) << "))";
        out << ")";
    }
    out << "))\n";
    return out.str();
}

Netlist schematicNetlist(const Schematic& schematic) {
    Netlist netlist;
    // The parts of all sheets.
    const Schematic all = flattenSchematic(schematic);
    std::map<std::string, const SchSymbol*> mapped;   // parts whose pins have other numbers than their pads
    for (const SchSymbol& symbol : all.symbols) {
        // Power symbols and marks (references that begin with '#') are not parts of the board.
        if (symbol.symbol.power || (!symbol.reference.empty() && symbol.reference.front() == '#')) {
            continue;
        }
        // The units of one part are one component.
        if (std::any_of(netlist.components.begin(), netlist.components.end(), [&](const NetlistComponent& c) { return c.reference == symbol.reference; })) {
            continue;
        }
        NetlistComponent component;
        component.reference = symbol.reference;
        component.value = symbol.value;
        component.footprint = symbol.footprint;
        component.doNotPlace = symbol.doNotPlace;
        component.fields = symbol.fields;
        if (symbol.fields.count(kPinMapField)) mapped[symbol.reference] = &symbol;
        netlist.components.push_back(component);
    }
    const SchConnectivity nets = findSchematicNets(schematic);
    const Directives says = directivesOf(schematic, nets);
    for (NetlistComponent& component : netlist.components) {
        if (says.notPlaced.count(component.reference)) component.doNotPlace = true;
        if (const auto classes = says.partClasses.find(component.reference); classes != says.partClasses.end()) component.partClasses = classes->second;
    }
    for (const SchNet& net : nets.nets) {
        NetlistNet entry;
        entry.name = net.name;
        if (const auto said = says.netClasses.find(net.name); said != says.netClasses.end()) entry.netClass = said->second;
        for (const auto& [reference, pin] : net.pins) {
            if (!reference.empty() && reference.front() == '#') continue;
            // One pin of a symbol can stand for several pads of the footprint.
            const auto own = mapped.find(reference);
            for (const std::string& pad : own != mapped.end() ? padsOfPin(*own->second, pin) : expandPinNumber(pin)) {
                entry.pins.emplace_back(reference, pad);
            }
        }
        netlist.nets.push_back(entry);
    }
    return netlist;
}

// ---- whole projects -------------------------------------------------------------

namespace {

std::string readFile(const std::filesystem::path& path);

// The variables a project names in its .kicad_pro (${VERSION} and the like), filled into the text of one of its files.
std::map<std::string, std::string> projectVariables(const std::filesystem::path& project) {
    std::map<std::string, std::string> variables;
    if (!std::filesystem::exists(project)) return variables;
    const nlohmann::json read = nlohmann::json::parse(readFile(project), nullptr, false);
    if (!read.is_object() || !read.contains("text_variables") || !read["text_variables"].is_object()) return variables;
    for (const auto& [name, value] : read["text_variables"].items()) if (value.is_string()) variables[name] = value.get<std::string>();
    return variables;
}

void fillVariables(std::string& text, const std::map<std::string, std::string>& variables) {
    for (const auto& [name, value] : variables) {
        std::string written;   // as it stands between quotes in the file
        for (char c : value) {
            if (c == '\n') { written += "\\n"; continue; }
            if (c == '"' || c == '\\') written += '\\';
            written += c;
        }
        const std::string wanted = "${" + name + "}";
        for (std::size_t at = 0; (at = text.find(wanted, at)) != std::string::npos; at += written.size()) text.replace(at, wanted.size(), written);
    }
}

std::string readFile(const std::filesystem::path& path) {
    return readTextFile(path.string());
}

std::string afterColon(const std::string& name) {
    const std::size_t colon = name.find(':');
    return colon == std::string::npos ? name : name.substr(colon + 1);
}

// A point of a schematic: millimetres with Y down become nanometres with Y up.
Point schPoint(const Node& node, std::size_t first = 0) { return {fromMm(node.number(first)), -fromMm(node.number(first + 1))}; }

// A sheet at the top of a project: its file, its name, and by what the parts of it are found.
struct TopSheet {
    std::filesystem::path file;
    std::string name, uuid;
};

struct SchReader {
    KicadProjectReport* report;
    std::set<std::string> skipped;
    std::vector<std::filesystem::path> open;   // the sheets being read, one in the other
    std::map<std::string, std::string> variables = {};   // of the project
    int sheetsRead = 0;

    void note(const std::string& text) {
        if (report && skipped.insert(text).second) report->notes.push_back(text);
    }

    // `instance`: the path of this sheet in the project ("/<root uuid>/<sheet uuid>..."), by which
    // a sheet that is used more than once tells its parts' references apart.
    Schematic read(const std::filesystem::path& path, const std::string& instance, int depth) {
        // Ten sheets, each with ten times the next in it, are ten files and ten thousand million drawings.
        if (++sheetsRead > 10'000) throw std::runtime_error("The project has too many sheets");
        if (depth > 16) {
            throw std::runtime_error("The sheets of " + path.string() + " lie in each other without end");
        }
        // A sheet of KiCad 5 or before (.sch) is first written as a KiCad 6 one, with the symbols of the
        // project's cache library (and of a rescue library, where KiCad made one).
        std::string text = readFile(path);
        fillVariables(text, variables);
        if (path.extension() == ".sch") {
            if (!legacyRead) {
                legacyRead = true;
                std::vector<std::string> libraries;
                for (const auto& entry : std::filesystem::directory_iterator(path.parent_path())) {
                    const std::string name = entry.path().filename().string();
                    if (entry.path().extension() == ".lib" && (name.find("-cache") != std::string::npos || name.find("-rescue") != std::string::npos)) {
                        libraries.push_back(readFile(entry.path()));
                    }
                }
                // Then the project's own libraries its sym-lib-table names (${KIPRJMOD}/...), for symbols the cache lacks.
                const std::filesystem::path table = path.parent_path() / "sym-lib-table";
                if (std::filesystem::exists(table)) {
                    const std::string listed = readFile(table);
                    const std::string mark = "${KIPRJMOD}/";
                    for (std::size_t at = listed.find(mark); at != std::string::npos; at = listed.find(mark, at + 1)) {
                        const std::size_t end = listed.find(')', at);
                        const std::filesystem::path file = path.parent_path() / listed.substr(at + mark.size(), end - at - mark.size());
                        if (file.extension() == ".lib" && std::filesystem::exists(file)) libraries.push_back(readFile(file));
                    }
                }
                legacy = readLegacyLibraries(libraries);
                if (libraries.empty()) note("The KiCad 5 project has no symbol cache library (-cache.lib); its parts are left out.");
            }
            std::vector<std::string> missing;
            text = legacySchematicToKicad(text, legacy, "legacy-root", &missing);
            for (const std::string& name : missing) note("The cache library does not hold the symbol " + name + "; parts of it are left out.");
        }
        const Node root = Parser(text).parse("schematic");
        const bool oldPictures = root.child("version") && root.child("version")->number(0) <= 20230121;
        if (root.head() != "kicad_sch") {
            throw std::runtime_error(path.string() + " is not a KiCad schematic");
        }
        Schematic schematic;
        if (report) ++report->sheets;
        const std::string uuid = root.child("uuid") ? root.child("uuid")->value(0) : std::string();
        const std::string here = instance.empty() ? "/" + uuid : instance;
        if (const Node* all = instance.empty() ? root.child("symbol_instances") : nullptr) {
            for (const Node& path : all->items) if (path.head() == "path") instancesOfAll[path.value(0)] = path;
        }

        // The paper: KiCad's page starts at its upper left corner.
        bool noPaper = !root.child("paper");
        if (const Node* paper = root.child("paper")) {
            schematic.sheet.paper = paperFromKicad(paper->value(0));
            if (schematic.sheet.paper == "User") {
                // (paper "User" 431.8 279.4 [portrait])
                schematic.sheet.userWidth = paper->number(1);
                schematic.sheet.userHeight = paper->number(2);
                schematic.sheet.landscape = paper->value(3) != "portrait" && schematic.sheet.userWidth >= schematic.sheet.userHeight;
            } else {
                schematic.sheet.landscape = paper->value(1) != "portrait";
            }
            if (sheetSize(schematic.sheet).first <= 0) {
                schematic.sheet.paper = "A4";
                noPaper = true;
            } else {
                schematic.sheet.origin = {0, -fromMm(sheetSize(schematic.sheet).second)};
            }
        }
        if (const Node* title = root.child("title_block")) {
            if (const Node* n = title->child("title")) schematic.sheet.title = n->value(0);
            if (const Node* n = title->child("date")) schematic.sheet.date = n->value(0);
            if (const Node* n = title->child("rev")) schematic.sheet.revision = n->value(0);
            if (const Node* n = title->child("company")) schematic.sheet.company = n->value(0);
            // (comment 1 "...") up to (comment 9 "...")
            for (const Node& comment : title->items) {
                if (comment.head() != "comment") continue;
                const int number = static_cast<int>(comment.number(0));
                if (number >= 1 && number <= 9) schematic.sheet.comments[static_cast<std::size_t>(number - 1)] = comment.value(1);
            }
        }

        std::map<std::string, SymbolDef> library;
        if (const Node* symbols = root.child("lib_symbols")) {
            for (SymbolDef& symbol : symbolsFromNode(*symbols)) {
                library[symbol.name] = symbol;
            }
        }
        // Bus aliases: a name for a set of signals. They are kept by name; the labels stay as written.
        for (const Node& item : root.items) {
            if (item.head() != "bus_alias") continue;
            std::string members;
            if (const Node* list = item.child("members")) {
                for (std::size_t i = 0; i < list->items.size(); ++i) {
                    if (!list->value(i).empty()) members += (members.empty() ? "" : " ") + list->value(i);
                }
            }
            if (validBusAliasName(item.value(0)) && !members.empty()) schematic.busAliases[item.value(0)] = members;
        }
        std::vector<Point> junctions;
        struct Flag { Point at; std::string netClass, partClass; };
        std::vector<Flag> flags;
        for (const Node& item : root.items) {
            const std::string& kind = item.head();
            const std::size_t drawnBefore = schematic.drawings.size();
            if (kind == "wire" || kind == "bus") {
                const Node* points = item.child("pts");
                if (!points) continue;
                std::vector<Point> corners;
                for (const Node& point : points->items) {
                    if (point.head() == "xy") corners.push_back(schPoint(point));
                }
                SchLine look;
                readLook(item, look.width, look.colour, look.stroke);
                if (look.stroke == SymbolGraphic::Stroke::Solid) look.stroke = SymbolGraphic::Stroke::Default;
                for (std::size_t i = 1; i < corners.size(); ++i) {
                    if (!(corners[i - 1] == corners[i])) schematic.wires.push_back({corners[i - 1], corners[i], kind == "bus", look});
                }
            } else if (kind == "bus_entry" && item.child("at") && item.child("size")) {
                const Point at = schPoint(*item.child("at"));
                const Point size = schPoint(*item.child("size"));
                schematic.wires.push_back({at, {at.x + size.x, at.y + size.y}, false});
            } else if (kind == "junction" && item.child("at")) {
                junctions.push_back(schPoint(*item.child("at")));
            } else if (kind == "no_connect" && item.child("at")) {
                schematic.noConnects.push_back(schPoint(*item.child("at")));
            } else if ((kind == "label" || kind == "hierarchical_label" || kind == "global_label") && item.child("at")) {
                // A hierarchical label is the name the pin of the sheet's box ties to; a global one the same net everywhere.
                SchLabel label{item.value(0), schPoint(*item.child("at")), kind == "global_label"};
                label.hierarchical = kind == "hierarchical_label";
                if (const Node* shape = item.child("shape")) labelShapeNamed(shape->value(0), label.shape);
                // The way it runs: the angle, and (justify right) when the text ends at its place.
                const int angle = ((static_cast<int>(std::lround(item.child("at")->number(2))) % 360) + 360) % 360 / 90 * 90;
                bool right = false, justified = false;
                if (const Node* effects = item.child("effects")) {
                    if (const Node* justify = effects->child("justify")) {
                        for (std::size_t n = 0; n + 1 < justify->items.size(); ++n) {
                            if (justify->value(n) == "right") right = true, justified = true;
                            if (justify->value(n) == "left") justified = true;
                        }
                    }
                }
                if (justified) {
                    label.rotation = angle % 180 == 0 ? (right ? 180 : 0) : (right ? 270 : 90);
                } else {
                    label.rotation = angle;
                }
                schematic.labels.push_back(label);
            } else if (kind == "text" && item.child("at")) {
                SchText note;
                note.text = item.value(0);
                note.at = schPoint(*item.child("at"));
                note.rotation = static_cast<int>(item.child("at")->number(2)) % 180 == 90 ? 90 : 0;
                noteFont(note, item.child("effects"));
                note.at = noteStart(note, item.child("effects"));
                if (!note.text.empty()) schematic.texts.push_back(note);
            } else if (kind == "symbol" && item.child("lib_id")) {
                readSymbol(item, library, here, schematic);
            } else if (kind == "polyline" && item.child("pts")) {
                std::vector<Point> corners;
                for (const Node& point : item.child("pts")->items) {
                    if (point.head() == "xy") corners.push_back(schPoint(point));
                }
                if (corners.size() >= 4 && corners.front() == corners.back()) {
                    // A polyline that comes back to its start is one shape.
                    corners.pop_back();
                    SymbolGraphic shape;
                    shape.kind = SymbolGraphic::Kind::Polygon;
                    shape.a = corners.front();
                    shape.points = std::move(corners);
                    schematic.drawings.push_back(std::move(shape));
                } else {
                    for (std::size_t i = 1; i < corners.size(); ++i) {
                        schematic.drawings.push_back({SymbolGraphic::Kind::Line, corners[i - 1], corners[i], 0, false});
                    }
                }
            } else if (kind == "rectangle" && item.child("start") && item.child("end")) {
                schematic.drawings.push_back({SymbolGraphic::Kind::Rect, schPoint(*item.child("start")), schPoint(*item.child("end")), 0, false});
            } else if (kind == "circle" && item.child("center") && item.child("radius")) {
                schematic.drawings.push_back({SymbolGraphic::Kind::Circle, schPoint(*item.child("center")), {}, fromMm(item.child("radius")->number(0)), false});
            } else if (kind == "arc" && item.child("start") && item.child("mid") && item.child("end")) {
                const Point from = schPoint(*item.child("start")), to = schPoint(*item.child("end"));
                const Coord bow = arcBow(from, to, schPoint(*item.child("mid")));
                if (!(from == to) && bow != 0) schematic.drawings.push_back({SymbolGraphic::Kind::Arc, from, to, bow, false});
            } else if (kind == "text_box" && item.child("at")) {
                // The words of a text box are kept as a note, broken at its width; its frame as a drawing.
                SchText words;
                words.text = item.value(0);
                const Point corner = schPoint(*item.child("at"));
                const Node* room = item.child("size");
                const Node* effects = item.child("effects");
                noteFont(words, effects);
                const double wide = room ? std::abs(room->number(0)) : 0, high = room ? std::abs(room->number(1)) : 0;
                const double margin = item.child("margins") ? item.child("margins")->number(0) : toMm(words.size) * 0.75;
                words.text = brokenAt(words.text, toMm(words.size), wide - 2 * margin);
                // In the box the words begin at the upper left, unless they are said to stand elsewhere in it.
                bool left = false, right = false, top = false, bottom = false;
                if (const Node* justify = effects ? effects->child("justify") : nullptr) {
                    for (std::size_t n = 0; n + 1 < justify->items.size(); ++n) {
                        left = left || justify->value(n) == "left", right = right || justify->value(n) == "right";
                        top = top || justify->value(n) == "top", bottom = bottom || justify->value(n) == "bottom";
                    }
                }
                const double x = left ? margin : right ? wide - margin : wide / 2, y = top ? margin : bottom ? high - margin : high / 2;
                words.at = {corner.x + fromMm(x), corner.y - fromMm(y)};
                words.at = noteStart(words, effects);
                if (!words.text.empty()) schematic.texts.push_back(words);
                if (room) schematic.drawings.push_back({SymbolGraphic::Kind::Rect, corner, {corner.x + fromMm(wide), corner.y - fromMm(high)}, 0, false});
            } else if (kind == "image" && item.child("at") && item.child("data")) {
                // The picture is placed by its middle; its bytes are Base64 in one or more strings.
                std::string text;
                for (const Node& part : item.child("data")->items) {
                    if (!part.isList && part.text != "data") text += part.text;
                }
                const double scale = item.child("scale") ? item.child("scale")->number(0) : 1.0;
                // Up to KiCad 7 the file counts every picture as one of 300 dots per inch, whatever the picture says.
                SchImage image = makeImage(fromBase64(text), {}, scale > 0 ? scale : 1.0, oldPictures ? 300 : 0);
                if (image.data.empty()) {
                    note("A picture on the sheet that is no PNG or JPEG is left out.");
                } else {
                    const Point middle = schPoint(*item.child("at"));
                    image.at = {middle.x - image.width / 2, middle.y - image.height / 2};
                    schematic.images.push_back(image);
                }
            } else if (kind == "table" && item.child("column_count") && item.child("cells")) {
                SchTable table;
                const int columns = std::max(1, static_cast<int>(item.child("column_count")->number(0)));
                if (const Node* widths = item.child("column_widths")) {
                    for (std::size_t n = 0; n + 1 < widths->items.size(); ++n) table.columns.push_back(fromMm(widths->number(n)));
                }
                if (const Node* heights = item.child("row_heights")) {
                    for (std::size_t n = 0; n + 1 < heights->items.size(); ++n) table.rows.push_back(fromMm(heights->number(n)));
                }
                std::vector<std::string> texts;
                std::vector<char> aligns;
                std::vector<std::pair<int, int>> spans;   // columns, rows of each cell; 0 0 under a joined one
                bool first = true;
                for (const Node& cell : item.child("cells")->items) {
                    if (cell.head() != "table_cell") continue;
                    texts.push_back(cell.value(0));
                    char align = 'c';   // KiCad: neither left nor right is the middle
                    if (const Node* effects = cell.child("effects")) {
                        if (const Node* justify = effects->child("justify")) {
                            for (std::size_t k = 0; k < justify->items.size(); ++k) {
                                if (justify->value(k) == "left") align = 'l';
                                if (justify->value(k) == "right") align = 'r';
                            }
                        }
                    }
                    aligns.push_back(align);
                    if (const Node* span = cell.child("span"); span && span->items.size() >= 3) {
                        spans.push_back({static_cast<int>(span->number(0)), static_cast<int>(span->number(1))});
                    } else {
                        spans.push_back({1, 1});
                    }
                    if (first && cell.child("at")) table.at = schPoint(*cell.child("at"));
                    if (first) {
                        if (const Node* effects = cell.child("effects")) {
                            if (const Node* font = effects->child("font")) {
                                if (const Node* size = font->child("size")) table.textSize = fromMm(size->number(0));
                            }
                        }
                    }
                    first = false;
                }
                const int rows = std::max(static_cast<int>(table.rows.size()), (static_cast<int>(texts.size()) + columns - 1) / columns);
                table.resize(rows, columns);
                for (std::size_t n = 0; n < texts.size(); ++n) table.cells[n / static_cast<std::size_t>(columns)][n % static_cast<std::size_t>(columns)] = texts[n];
                table.align.assign(static_cast<std::size_t>(rows), std::string(static_cast<std::size_t>(columns), 'l'));
                for (std::size_t n = 0; n < aligns.size(); ++n) {
                    const int r = static_cast<int>(n) / columns, c = static_cast<int>(n) % columns;
                    table.align[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] = aligns[n];
                    if (spans[n].first > 1 || spans[n].second > 1) table.merge(r, c, std::max(1, spans[n].second), std::max(1, spans[n].first));
                }
                if (const Node* border = item.child("border")) {
                    if (const Node* header = border->child("header")) table.header = header->value(0) != "no";
                }
                schematic.tables.push_back(table);
            } else if (kind == "rule_area" && item.child("polyline") && item.child("polyline")->child("pts")) {
                SymbolGraphic area;
                area.kind = SymbolGraphic::Kind::Polygon, area.area = true;
                for (const Node& point : item.child("polyline")->child("pts")->items) if (point.head() == "xy") area.points.push_back(schPoint(point));
                if (area.points.size() >= 4 && area.points.front() == area.points.back()) area.points.pop_back();
                if (const Node* dnp = item.child("dnp")) area.notPlaced = dnp->value(0) == "yes";
                if (area.points.size() >= 3) {
                    area.a = area.points.front();
                    schematic.drawings.push_back(std::move(area));
                }
            } else if ((kind == "netclass_flag" || kind == "directive_label") && item.child("at")) {
                Flag flag;
                flag.at = schPoint(*item.child("at"));
                for (const Node& property : item.items) {
                    if (property.head() != "property" || property.value(1).empty()) continue;
                    std::string* into = lower(property.value(0)) == "netclass" ? &flag.netClass : property.value(0) == kPartClassField ? &flag.partClass : nullptr;
                    if (into) *into += (into->empty() ? "" : ", ") + property.value(1);
                }
                flags.push_back(std::move(flag));
            }
            // The lines of what was drawn: solid where KiCad says nothing else.
            for (std::size_t d = drawnBefore; d < schematic.drawings.size(); ++d) {
                SymbolGraphic& drawn = schematic.drawings[d];
                if (drawn.area) continue;   // dashed
                drawn.stroke = SymbolGraphic::Stroke::Solid;
                readLook(item, drawn.width, drawn.colour, drawn.stroke);
                const Node* fill = item.child("fill");
                const Node* type = fill ? fill->child("type") : nullptr;
                drawn.filled = type && type->value(0) != "none" && drawn.kind != SymbolGraphic::Kind::Line && drawn.kind != SymbolGraphic::Kind::Arc;
            }
        }
        // A directive on the border of a rule area says something of what is in the area, any other of the wire it is on.
        for (const Flag& flag : flags) {
            bool taken = false;
            for (SymbolGraphic& area : schematic.drawings) {
                const std::vector<Point> ring = areaCorners(area);
                for (std::size_t i = 0; i < ring.size(); ++i) {
                    if (distance(Shape::circle(toVec(flag.at), 0), Shape::capsule(toVec(ring[i]), toVec(ring[(i + 1) % ring.size()]), 0)) > 5'000) continue;
                    const auto join = [](std::string& into, const std::string& more) { if (!more.empty()) into += (into.empty() ? "" : ", ") + more; };
                    join(area.netClass, flag.netClass), join(area.partClass, flag.partClass);
                    taken = true;
                    break;
                }
            }
            if (taken || flag.netClass.empty()) continue;
            SchText written;
            written.text = flag.netClass, written.at = flag.at, written.size = fromMm(1.27), written.italic = true, written.directive = true;
            schematic.texts.push_back(std::move(written));
        }
        // KiCad joins crossing wires only where a junction dot sits; here a wire joins another
        // where it ends on it. So a wire is cut in two where a junction lies on its middle.
        for (Point at : junctions) {
            const std::size_t count = schematic.wires.size();
            for (std::size_t w = 0; w < count; ++w) {
                const SchWire wire = schematic.wires[w];
                const bool inside = !(wire.a == at) && !(wire.b == at) &&
                                    core::crossOf(wire.a, wire.b, at) == 0 &&
                                    at.x >= std::min(wire.a.x, wire.b.x) && at.x <= std::max(wire.a.x, wire.b.x) &&
                                    at.y >= std::min(wire.a.y, wire.b.y) && at.y <= std::max(wire.a.y, wire.b.y);
                if (inside) {
                    schematic.wires[w].b = at;
                    schematic.wires.push_back({at, wire.b, wire.bus, wire.line});
                }
            }
        }
        if (report) {
            report->wires += static_cast<int>(schematic.wires.size());
            report->labels += static_cast<int>(schematic.labels.size());
        }

        // The sheets inside this one.
        std::map<std::string, int> usedFiles;
        for (const Node& item : root.items) {
            if (item.head() != "sheet" || !item.child("at") || !item.child("size")) continue;
            SchSheetBox box;
            std::string file;
            std::map<std::string, std::string> own;   // the variables of this box: its fields, its page
            for (const Node& property : item.items) {
                if (property.head() != "property") continue;
                own[property.value(0)] = property.value(1);
                if (property.value(0) == "Sheetname" || property.value(0) == "Sheet name") box.name = property.value(1);
                if (property.value(0) == "Sheetfile" || property.value(0) == "Sheet file") file = property.value(1);
            }
            const Node& at = *item.child("at");
            const Node& size = *item.child("size");
            box.width = fromMm(size.number(0));
            box.height = fromMm(size.number(1));
            box.position = {fromMm(at.number(0)), -fromMm(at.number(1)) - box.height};
            for (const Node& pin : item.items) {
                if (pin.head() == "pin" && pin.child("at")) {
                    // (pin "VIN" input (at ...)): the word after the name is its shape.
                    SheetPin read{pin.value(0), schPoint(*pin.child("at"))};
                    labelShapeNamed(pin.value(1), read.shape);
                    box.pins.push_back(read);
                }
            }
            if (box.name.empty()) box.name = std::filesystem::path(file).stem().string();
            // Names of boxes are told apart on one sheet.
            const std::string wanted = box.name;
            for (int n = 2; std::any_of(schematic.boxes.begin(), schematic.boxes.end(), [&](const SchSheetBox& b) { return b.name == box.name; }); ++n) {
                box.name = wanted + " " + std::to_string(n);
            }
            const std::string below = here + "/" + (item.child("uuid") ? item.child("uuid")->value(0) : std::string());
            own["SHEETNAME"] = box.name;
            own["SHEETFILE"] = file;
            own["SHEETPATH"] = (sheetPath.empty() ? "/" : sheetPath) + box.name + "/";
            if (const Node* instances = item.child("instances")) {
                for (const Node& project : instances->items) {
                    if (project.head() != "project") continue;
                    for (const Node& use : project.items) {
                        if (use.head() == "path" && (use.value(0) == here || use.value(0) == below) && use.child("page")) own["#"] = use.child("page")->value(0);
                    }
                }
            }
            for (SheetPin& pin : box.pins) fillNames(pin.name, own);
            const int index = schematic.addSheet(box);
            if (file.empty()) {
                note("A sheet box without a file was left empty.");
                continue;
            }
            const FrameTemplate frame = schematic.children[static_cast<std::size_t>(index)].frame;
            // A sheet that is not there stays empty, the rest of the project comes over; one that lies in itself has no end.
            const std::filesystem::path inside = path.parent_path() / file;
            std::error_code gone;
            if (!std::filesystem::is_regular_file(inside, gone)) {
                note("The sheet " + inside.filename().string() + " is missing: it stays empty.");
                continue;
            }
            const std::filesystem::path whole = std::filesystem::weakly_canonical(inside, gone);
            if (std::find(open.begin(), open.end(), whole) != open.end()) throw std::runtime_error("The sheet " + inside.string() + " lies in itself");
            open.push_back(whole);
            const std::string outside = sheetPath;
            sheetPath = own["SHEETPATH"];
            Schematic& child = schematic.children[static_cast<std::size_t>(index)];
            child = read(inside, below, depth + 1);
            sheetPath = outside;
            open.pop_back();
            for (SchLabel& label : child.labels) fillNames(label.net, own);
            for (SchSymbol& symbol : child.symbols) fillNames(symbol.value, own);
            schematic.children[static_cast<std::size_t>(index)].frame = frame;
            schematic.boxes[static_cast<std::size_t>(index)].drawing = whole.string();   // until nameShared()
            // One file used by more boxes of this sheet is one drawing: the later boxes repeat the first.
            // The parts are paired by their order in the file; each use keeps its own references.
            const auto first = usedFiles.find(file);
            if (first == usedFiles.end()) {
                usedFiles[file] = index;
            } else if (sameNames(schematic.children[static_cast<std::size_t>(first->second)], child)) {
                schematic.boxes[static_cast<std::size_t>(index)].copyOf = schematic.boxes[static_cast<std::size_t>(first->second)].name;
            }
        }
        if (noPaper) choosePaper(schematic);
        return schematic;
    }

    void readSymbol(const Node& item, const std::map<std::string, SymbolDef>& library, const std::string& here, Schematic& schematic) {
        const std::string id = item.child("lib_name") ? item.child("lib_name")->value(0) : item.child("lib_id")->value(0);
        auto found = library.find(id);
        if (found == library.end()) found = library.find(item.child("lib_id")->value(0));
        if (found == library.end()) {
            note("The schematic does not hold the symbol " + id + "; parts of it are left out.");
            return;
        }
        SchSymbol part;
        part.unit = item.child("unit") ? std::max(1, static_cast<int>(item.child("unit")->number(0))) : 1;
        // A sheet used more than once gives each use its own references. KiCad 7 and later write them with the part, by
        // the path of the sheet; KiCad 6 wrote them all at the end of the top sheet, by the path of the part.
        const Node* mine = nullptr;
        if (const Node* instances = item.child("instances")) {
            for (const Node& project : instances->items) {
                if (project.head() != "project") continue;
                for (const Node& path : project.items) {
                    if (path.head() == "path" && path.value(0) == here && path.child("reference")) mine = &path;
                }
            }
        }
        if (!mine && item.child("uuid")) {
            const std::size_t second = here.find('/', 1);
            const auto listed = instancesOfAll.find((second == std::string::npos ? std::string() : here.substr(second)) + "/" + item.child("uuid")->value(0));
            if (listed != instancesOfAll.end()) mine = &listed->second;
        }
        if (mine && mine->child("unit") && mine->child("unit")->number(0) >= 1) part.unit = static_cast<int>(mine->child("unit")->number(0));
        part.symbol = symbolUnit(found->second, std::min(part.unit, std::max(1, found->second.units)));
        part.symbol.name = afterColon(part.symbol.name);
        const Node& at = *item.child("at");
        part.position = schPoint(at);
        // KiCad turns the part, then mirrors the picture on the sheet; here a part is mirrored
        // left to right first and turned after. The same picture comes out of this:
        const int angle = ((static_cast<int>(at.number(2)) % 360) + 360) % 360;
        const std::string mirror = item.child("mirror") ? item.child("mirror")->value(0) : std::string();
        if (mirror == "x") {
            part.mirror = true;
            part.rotation = (180 - angle + 360) % 360;
        } else if (mirror == "y") {
            part.mirror = true;
            part.rotation = (360 - angle) % 360;
        } else {
            part.rotation = angle;
        }
        if (const Node* dnp = item.child("dnp")) part.doNotPlace = dnp->value(0) == "yes";
        const Node *referenceField = nullptr, *valueField = nullptr;
        for (const Node& property : item.items) {
            if (property.head() != "property") continue;
            const std::string& key = property.value(0);
            const std::string& content = property.value(1);
            if (key == "Reference") {
                part.reference = content;
                part.hideReference = isHidden(property);
                referenceField = &property;
            } else if (key == "Value") {
                part.value = content;
                part.hideValue = isHidden(property);
                valueField = &property;
            } else if (key == "Footprint") {
                part.footprint = afterColon(content);
            } else if (key == "ki_fp_filters" || key == "ki_locked" || key == "ki_keywords" || content.empty() || content == "~" || content == "-") {
                // Not a parameter of the part, or no value given.
            } else {
                part.fields[symbolFieldName(key)] = content;
            }
        }
        if (mine && mine->child("reference")) part.reference = mine->child("reference")->value(0);
        if (mine && mine->child("value") && !mine->child("value")->value(0).empty()) part.value = mine->child("value")->value(0);
        if (mine && mine->child("footprint") && !mine->child("footprint")->value(0).empty()) part.footprint = afterColon(mine->child("footprint")->value(0));
        // A power symbol names a net by its supply input pin. One without such a pin (PWR_FLAG,
        // which only tells the check that the net is supplied) is a mark, not a name: were it
        // taken for a name, every net with such a flag would become one net.
        if (part.symbol.power && std::none_of(part.symbol.pins.begin(), part.symbol.pins.end(), [](const SymbolPin& pin) { return pin.type == PinType::PowerIn; })) {
            part.symbol.power = false;
            part.hideReference = true;
            if (part.reference.empty() || part.reference.front() != '#') part.reference = "#" + part.reference;
        }
        if (part.symbol.power && part.value.empty()) part.value = part.symbol.name;
        // The reference and the value stand where KiCad writes them, as large and turned as there. KiCad keeps such a
        // text turned with the part: its way and the side it is justified to go through the turn and the mirror of the
        // part, then it is written level or upwards around the middle that comes out.
        const SymbolTexts usual = symbolTexts(part);
        const auto place = [&](const Node* field, const std::string& text, Point usualPlace, double usualSize, bool& upright, Coord& size, Point& shift) {
            if (!field || !field->child("at") || text.empty()) return;
            double height = 1.27;
            double along = 0, over = 0;   // where the middle lies from the place, in halves of the text
            if (const Node* effects = field->child("effects")) {
                if (const Node* font = effects->child("font"); font && font->child("size")) height = std::clamp(font->child("size")->number(0), 0.1, 50.0);
                if (const Node* justify = effects->child("justify")) {
                    for (std::size_t n = 0; n + 1 < justify->items.size(); ++n) {
                        const std::string& side = justify->value(n);
                        if (side == "left") along = 1;
                        else if (side == "right") along = -1;
                        else if (side == "bottom") over = 1;
                        else if (side == "top") over = -1;
                    }
                }
            }
            if (std::abs(height - 1.27) > 0.01) size = fromMm(height * kKicadLetters);
            const double font = size > 0 ? static_cast<double>(size) : usualSize * 1e6;
            const double wide = core::emText(text, core::strokeFace()).width * font / 2, tall = 0.75 * font / 2;
            const bool up = static_cast<int>(std::lround(field->child("at")->number(2))) % 180 != 0;
            const Point local = up ? Point{static_cast<Coord>(-over * tall), static_cast<Coord>(along * wide)}
                                   : Point{static_cast<Coord>(along * wide), static_cast<Coord>(over * tall)};
            const Point turned = symbolPoint(part, local), origin = symbolPoint(part, {0, 0});
            const Point at = schPoint(*field->child("at"));
            const Point middle{at.x + turned.x - origin.x, at.y + turned.y - origin.y};
            upright = up != (part.rotation % 180 != 0);
            const double back = usual.centred ? 0 : wide;
            const Point start = upright ? Point{middle.x + static_cast<Coord>(tall), middle.y - static_cast<Coord>(back)}
                                        : Point{middle.x - static_cast<Coord>(back), middle.y - static_cast<Coord>(tall)};
            shift = {start.x - usualPlace.x, start.y - usualPlace.y};
        };
        if (usual.hasReference) place(referenceField, referenceText(part), usual.reference, 1.8, part.referenceUpright, part.referenceSize, part.referenceShift);
        place(valueField, part.value, usual.value, 1.5, part.valueUpright, part.valueSize, part.valueShift);
        schematic.symbols.push_back(part);
        if (report) ++report->symbols;
        // KiCad joins a hidden supply pin to the net of the pin's name without a wire (the VCC
        // and GND of logic chips). Here that is a power symbol of that name on the pin, not shown.
        if (!part.symbol.power) {
            for (const SymbolPin& pin : part.symbol.pins) {
                if (!pin.hidden || pin.type != PinType::PowerIn || pin.name.empty()) continue;
                SchSymbol tie;
                tie.symbol.name = "IMPLICIT";
                tie.symbol.prefix = "#PWR";
                tie.symbol.power = true;
                SymbolPin joint;
                joint.number = "1";
                joint.length = 0;
                joint.hidden = true;
                joint.type = PinType::PowerIn;
                tie.symbol.pins.push_back(joint);
                tie.reference = "#PWR" + part.reference + "_" + pin.number;
                tie.value = pin.name;
                tie.hideValue = true;
                tie.position = pinPosition(part, pin);
                schematic.symbols.push_back(tie);
                implicit = true;
            }
        }
    }
    // ${name} in a net name, a value or the pin of a sheet, by the fields of the box the sheet is drawn as.
    static void fillNames(std::string& text, const std::map<std::string, std::string>& own) {
        for (std::size_t at = 0; (at = text.find("${", at)) != std::string::npos;) {
            const std::size_t end = text.find('}', at);
            if (end == std::string::npos) return;
            const auto value = own.find(text.substr(at + 2, end - at - 2));
            if (value == own.end()) { at = end; continue; }
            text.replace(at, end + 1 - at, value->second);
            at += value->second.size();
        }
    }
    // Several sheets at the top: here a sheet with a box for each, as they stand in the names of their nets
    // ("/Page1/OUT").
    Schematic readTops(const std::vector<TopSheet>& tops) {
        Schematic all;
        std::map<std::string, int> known;
        for (const TopSheet& top : tops) {
            SchSheetBox box;
            const std::string wanted = top.name.empty() ? top.file.stem().string() : top.name;
            box.name = wanted;
            for (int n = 2; std::any_of(all.boxes.begin(), all.boxes.end(), [&](const SchSheetBox& b) { return b.name == box.name; }); ++n) box.name = wanted + " " + std::to_string(n);
            const int at = static_cast<int>(all.boxes.size());
            box.position = {(at % 4) * (box.width + 6 * kSchematicGrid), -(at / 4 + 1) * (box.height + 6 * kSchematicGrid)};
            const int index = all.addSheet(box);
            std::error_code gone;
            const std::filesystem::path whole = std::filesystem::weakly_canonical(top.file, gone);
            std::map<std::string, std::string> own{{"SHEETNAME", box.name}, {"SHEETFILE", top.file.filename().string()}, {"SHEETPATH", "/" + box.name + "/"}, {"#", std::to_string(at + 1)}};
            open.assign(1, whole);
            sheetPath = own["SHEETPATH"];
            Schematic& child = all.children[static_cast<std::size_t>(index)];
            child = read(top.file, top.uuid.empty() ? std::string() : "/" + top.uuid, 0);
            open.clear(), sheetPath.clear();
            for (SchLabel& label : child.labels) fillNames(label.net, own);
            for (SchSymbol& symbol : child.symbols) fillNames(symbol.value, own);
            all.boxes[static_cast<std::size_t>(index)].drawing = whole.string();
            const auto [first, isNew] = known.try_emplace(whole.string(), index);
            if (!isNew && sameNames(all.children[static_cast<std::size_t>(first->second)], child)) {
                all.boxes[static_cast<std::size_t>(index)].copyOf = all.boxes[static_cast<std::size_t>(first->second)].name;
            }
        }
        note("The schematic has " + std::to_string(tops.size()) + " sheets at the top; here they are boxes of one sheet above them.");
        choosePaper(all);
        return all;
    }

    // Two uses of one file are one drawing only while their net names and supplies are the same (a name made of a
    // field of the box may differ).
    static bool sameNames(const Schematic& a, const Schematic& b) {
        if (a.labels.size() != b.labels.size() || a.symbols.size() != b.symbols.size() || a.children.size() != b.children.size()) return false;
        for (std::size_t i = 0; i < a.labels.size(); ++i) if (a.labels[i].net != b.labels[i].net) return false;
        for (std::size_t i = 0; i < a.symbols.size(); ++i) if (a.symbols[i].symbol.power && a.symbols[i].value != b.symbols[i].value) return false;
        for (std::size_t i = 0; i < a.children.size(); ++i) if (!sameNames(a.children[i], b.children[i])) return false;
        return true;
    }
    // A file used on different sheets is one drawing too: its boxes say so, those of the other files say nothing.
    static void nameShared(Schematic& root) {
        std::map<std::string, std::vector<SchSheetBox*>> boxes;       // of a file, in the order of the sheets
        std::map<std::string, std::vector<const Schematic*>> uses;    // what is behind them
        std::map<std::string, int> places;                            // without the boxes that repeat one of their sheet
        const std::function<void(Schematic&, bool)> gather = [&](Schematic& sheet, bool repeated) {
            for (std::size_t i = 0; i < std::min(sheet.boxes.size(), sheet.children.size()); ++i) {
                SchSheetBox& box = sheet.boxes[i];
                const bool again = repeated || !box.copyOf.empty();
                if (!box.drawing.empty()) {
                    boxes[box.drawing].push_back(&box), uses[box.drawing].push_back(&sheet.children[i]);
                    places[box.drawing] += again ? 0 : 1;
                }
                gather(sheet.children[i], again);
            }
        };
        gather(root, false);
        std::set<std::string> taken;
        for (auto& [file, all] : boxes) {
            std::string name;
            if (places[file] > 1) {
                const std::string stem = std::filesystem::path(file).stem().string();
                name = stem;
                for (int n = 2; !taken.insert(name).second; ++n) name = stem + " " + std::to_string(n);
            }
            for (std::size_t i = 0; i < all.size(); ++i) all[i]->drawing = sameNames(*uses[file].front(), *uses[file][i]) ? name : std::string();
        }
    }
    std::map<std::string, Node> instancesOfAll;   // of KiCad 6: "/<sheet>/<part>" -> its (path ...)
    std::string sheetPath;   // of the sheet being read, by the names of the boxes
    bool implicit = false;
    bool legacyRead = false;
    LegacyLibrary legacy;
};

}  // namespace

// The sheets the project file (.kicad_pro) lists as those at the top, KiCad 10 and later: as many as one likes beside
// one another. Those whose file is there; empty when the project says nothing of them.
static std::vector<TopSheet> topSheets(const std::filesystem::path& project, KicadProjectReport* report = nullptr) {
    std::vector<TopSheet> sheets;
    std::error_code gone;
    if (!std::filesystem::is_regular_file(project, gone)) return sheets;
    const nlohmann::json read = nlohmann::json::parse(readFile(project), nullptr, false);
    if (!read.is_object() || !read.contains("schematic") || !read["schematic"].is_object()) return sheets;
    const auto listed = read["schematic"].find("top_level_sheets");
    if (listed == read["schematic"].end() || !listed->is_array()) return sheets;
    for (const nlohmann::json& one : *listed) {
        const auto text = [&](const char* key) { return one.is_object() && one.contains(key) && one[key].is_string() ? one[key].get<std::string>() : std::string(); };
        const std::filesystem::path file = project.parent_path() / text("filename");
        if (text("filename").empty()) continue;
        if (!std::filesystem::is_regular_file(file, gone)) {
            if (report && listed->size() > 1) report->notes.push_back("The sheet " + file.filename().string() + " is missing and was left out.");
            continue;
        }
        sheets.push_back({file, text("name"), text("uuid")});
    }
    return sheets;
}

static Schematic readKicadSchematic(const std::filesystem::path& file, const std::filesystem::path& project, KicadProjectReport* report) {
    SchReader reader{report};
    reader.variables = projectVariables(project);
    const std::vector<TopSheet> tops = topSheets(project, report);
    Schematic schematic = tops.size() > 1 ? reader.readTops(tops) : reader.read(tops.empty() ? file : tops.front().file, std::string(), 0);
    reader.nameShared(schematic);
    if (reader.implicit) {
        reader.note("Hidden supply pins (VCC, GND of logic chips) are joined to the net of their name, as KiCad does, by power symbols that are not shown.");
    }
    // A plain net name of the top sheet spelled as a name known on every sheet is another net in KiCad ("/GND" beside
    // "GND"); here the two would be one, so its name says it is of the top sheet.
    std::set<std::string> everywhere;
    const std::function<void(const Schematic&)> collect = [&](const Schematic& sheet) {
        for (const SchLabel& label : sheet.labels) if (label.global) everywhere.insert(label.net);
        for (const SchSymbol& symbol : sheet.symbols) if (symbol.symbol.power && !symbol.symbol.localPower) everywhere.insert(symbol.value);
        for (const Schematic& child : sheet.children) collect(child);
    };
    collect(schematic);
    for (SchLabel& label : schematic.labels) {
        if (!label.global && !label.hierarchical && everywhere.count(label.net)) label.net = kTopSheetNet + label.net;
    }
    repeatSheets(schematic);  // one file used by more boxes: one drawing, the parts paired
    return schematic;
}

// What the project file beside a board refers to: the footprints by their numbers, places in KiCad's own coordinates.
struct KicadPlaces {
    std::map<std::string, std::size_t> footprints;
    double minX = 0, maxY = 0;
    bool microVias = false;
};

static void readKicadBoard(const std::string& text, Board& board, KicadProjectReport* report, KicadPlaces* places = nullptr) {
    Node root = Parser(text).parse("board");
    // KiCad 11 says where a footprint is with (transform (translate X Y) (rotate A) ...) instead of (at X Y A).
    for (Node& item : root.items) {
        if (item.head() != "footprint" || item.child("at") || !item.child("transform")) continue;
        const Node transform = *item.child("transform");
        Node at;
        at.isList = true;
        const auto word = [&](const std::string& text) { Node one; one.text = text; at.items.push_back(one); };
        word("at");
        const Node *move = transform.child("translate"), *turn = transform.child("rotate");
        word(move ? move->value(0) : "0"), word(move ? move->value(1) : "0"), word(turn ? turn->value(0) : "0");
        item.items.push_back(std::move(at));
    }
    if (root.head() != "kicad_pcb") {
        throw std::runtime_error("This is not a KiCad board");
    }
    std::set<std::string> said;
    const auto note = [&](const std::string& words) {
        if (report && said.insert(words).second) report->notes.push_back(words);
    };
    // The title block, whose fields the texts on the board may name; the schematic brings its own.
    if (const Node* title = root.child("title_block"); title && board.schematic.symbols.empty()) {
        SheetInfo& sheet = board.schematic.sheet;
        if (const Node* n = title->child("title")) sheet.title = n->value(0);
        if (const Node* n = title->child("date")) sheet.date = n->value(0);
        if (const Node* n = title->child("rev")) sheet.revision = n->value(0);
        if (const Node* n = title->child("company")) sheet.company = n->value(0);
        for (const Node& comment : title->items) {
            const int number = comment.head() == "comment" ? static_cast<int>(comment.number(0)) : 0;
            if (number >= 1 && number <= 9) sheet.comments[static_cast<std::size_t>(number - 1)] = comment.value(1);
        }
    }
    if (const Node* general = root.child("general")) {
        if (const Node* thickness = general->child("thickness")) board.thickness = fromMm(thickness->number(0));
    }
    // The copper layers, in the order they lie in the board: F.Cu, the inner ones by their number, B.Cu.
    // A copper layer is known by its kind (signal, power, mixed, jumper), not only by a name ending in
    // .Cu: KiCad 5 and before let the maker rename them - (1 GND signal) - and the tracks then name the
    // layer so. KiCad 6 and later keep the name In1.Cu and give the maker's name after the kind.
    std::vector<std::pair<int, std::string>> copper;
    std::map<std::string, std::string> copperAlias;  // the maker's name -> the layer's own name
    if (const Node* layers = root.child("layers")) {
        for (const Node& layer : layers->items) {
            if (!layer.isList || layer.items.size() < 2 || layer.items[0].isList || layer.items[1].isList) continue;
            const std::string& name = layer.items[1].text;
            const std::string kind = layer.items.size() > 2 && !layer.items[2].isList ? layer.items[2].text : std::string();
            const bool cu = (name.size() > 3 && name.compare(name.size() - 3, 3, ".Cu") == 0) ||
                            kind == "signal" || kind == "power" || kind == "mixed" || kind == "jumper";
            if (!cu) continue;
            const int ordinal = std::atoi(layer.items[0].text.c_str());
            const int order = name == "F.Cu" ? -1 : name == "B.Cu" ? 1000000 : ordinal;
            copper.emplace_back(order, name);
            if (layer.items.size() > 3 && !layer.items[3].isList && layer.items[3].text != "hide" && !layer.items[3].text.empty()) {
                copperAlias[layer.items[3].text] = name;
            }
        }
    }
    std::sort(copper.begin(), copper.end());
    board.copperLayers = std::max<int>(2, static_cast<int>(copper.size()));
    const auto layerOf = [&](const std::string& given) {
        const auto alias = copperAlias.find(given);
        const std::string& name = alias == copperAlias.end() ? given : alias->second;
        for (std::size_t i = 0; i < copper.size(); ++i) {
            if (copper[i].second == name) return static_cast<int>(i);
        }
        return name == "B.Cu" ? board.copperLayers - 1 : 0;
    };
    const auto isCopper = [&](const std::string& name) {
        if (name.size() >= 3 && name.compare(name.size() - 3, 3, ".Cu") == 0) return true;
        if (copperAlias.count(name)) return true;
        return std::any_of(copper.begin(), copper.end(), [&](const auto& layer) { return layer.second == name; });
    };
    // Nets by number (KiCad up to 9) or by name (KiCad 10).
    std::map<std::string, std::string> netNames;
    for (const Node& item : root.items) {
        if (item.head() == "net" && !item.value(1).empty()) netNames[item.value(0)] = item.value(1);
    }
    const auto netOf = [&](const Node& owner) {
        const Node* net = owner.child("net");
        if (!net) return 0;
        std::string name = net->value(1);
        if (name.empty()) {
            const auto found = netNames.find(net->value(0));
            name = found != netNames.end() ? found->second : net->value(0);
            if (found == netNames.end() && !netNames.empty()) name.clear();  // a bare number that names nothing
            if (name == "0" && netNames.empty()) name.clear();
        }
        return name.empty() ? 0 : board.addNet(name);
    };

    // The layer of a track: (layer "F.Cu"), or with its opening in the mask (layers "F.Cu" "F.Mask").
    const auto copperLayerOf = [&](const Node& track) {
        for (const char* which : {"layer", "layers"}) {
            const Node* named = track.child(which);
            for (std::size_t i = 1; named && i < named->items.size(); ++i) if (isCopper(named->items[i].text)) return layerOf(named->items[i].text);
        }
        return 0;
    };
    // The mask left open over a track, drawn as the opening it is.
    const auto openOver = [&](const Node& item, const Track& track) {
        const Node* named = item.child("layers");
        for (std::size_t i = 1; named && i < named->items.size(); ++i) {
            FootprintGraphic open;
            if (named->items[i].text.find(".Mask") == std::string::npos || !parseDrawLayer(named->items[i].text, open.layer, open.back)) continue;
            const Node* margin = item.child("solder_mask_margin");
            open.kind = track.bow != 0 ? FootprintGraphic::Kind::Arc : FootprintGraphic::Kind::Line;
            open.a = track.a, open.b = track.b, open.radius = track.bow;
            open.width = track.width + 2 * (margin ? fromMm(margin->number(0)) : board.rules.maskExpansion);
            if (open.width > 0) board.drawings.push_back(open);
        }
    };
    std::vector<std::pair<std::size_t, std::size_t>> freePads;   // footprint and pad
    // What each number in the file became, for the groups: footprints, tracks, vias, pours, keepouts or drawings, from the
    // first to before the last.
    struct Numbered { int kind; std::size_t first, last; };
    std::map<std::string, Numbered> numbered;
    const auto idOf = [](const Node& item) {
        for (const char* key : {"uuid", "tstamp", "id"}) if (const Node* id = item.child(key)) return id->value(0);
        return std::string();
    };
    const auto isLocked = [](const Node& item) {
        const Node* locked = item.child("locked");
        return (locked && locked->value(0) != "no") || std::any_of(item.items.begin(), item.items.end(), [](const Node& n) { return !n.isList && n.text == "locked"; });
    };

    // The outline: what is drawn on Edge.Cuts, as chains of lines.
    struct Piece {
        Vec2 a, b;
    };
    std::vector<Piece> pieces;
    std::vector<std::vector<Vec2>> closed;
    const auto plain = [](const Node& node, std::size_t first = 0) { return Vec2{node.number(first) * 1e6, node.number(first + 1) * 1e6}; };
    // A drawing on Edge.Cuts outside the footprints, or inside one (some boards draw their outline as a
    // footprint): there its points are turned and moved with the footprint.
    const auto outlineOf = [&](const Node& item, const std::string& kind, const std::function<Vec2(Vec2)>& toBoard) {
        const auto raw = [&](const Node& node, std::size_t first = 0) { return toBoard(plain(node, first)); };
        if (kind == "gr_line" && item.child("start") && item.child("end")) {
            pieces.push_back({raw(*item.child("start")), raw(*item.child("end"))});
        } else if (kind == "gr_rect" && item.child("start") && item.child("end")) {
            const Vec2 a = raw(*item.child("start")), b = raw(*item.child("end"));
            closed.push_back({a, {b.x, a.y}, b, {a.x, b.y}});
        } else if (kind == "gr_poly" && item.child("pts")) {
            std::vector<Vec2> corners;
            for (const Node& point : item.child("pts")->items) {
                if (point.head() == "xy") corners.push_back(raw(point));
            }
            if (corners.size() >= 3) closed.push_back(corners);
        } else if (kind == "gr_circle" && item.child("center") && item.child("end")) {
            const Vec2 c = raw(*item.child("center")), rim = raw(*item.child("end"));
            const double r = std::hypot(rim.x - c.x, rim.y - c.y);
            std::vector<Vec2> corners;
            for (int i = 0; i < 72; ++i) {
                const double a = i * 3.14159265358979323846 / 36;
                corners.push_back({c.x + r * std::cos(a), c.y + r * std::sin(a)});
            }
            closed.push_back(corners);
        } else if (kind == "gr_curve" && item.child("pts")) {
            // A cubic Bézier curve from its four points, as short straight pieces.
            std::vector<Vec2> control;
            for (const Node& point : item.child("pts")->items) {
                if (point.head() == "xy") control.push_back(raw(point));
            }
            if (control.size() == 4) {
                Vec2 last = control[0];
                for (int i = 1; i <= 16; ++i) {
                    const double t = i / 16.0, u = 1 - t;
                    const double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
                    const Vec2 next{a * control[0].x + b * control[1].x + c * control[2].x + d * control[3].x,
                                    a * control[0].y + b * control[1].y + c * control[2].y + d * control[3].y};
                    pieces.push_back({last, next});
                    last = next;
                }
            }
        } else if (kind == "gr_arc" && item.child("start") && item.child("mid") && item.child("end")) {
            const auto point = [&](const char* name) {
                const Vec2 p = raw(*item.child(name));
                return Point{checkedCoord(p.x), checkedCoord(p.y)};
            };
            for (const auto& [from, to] : arcChords(point("start"), point("mid"), point("end"))) {
                pieces.push_back({toVec(from), toVec(to)});
            }
        } else if (kind == "gr_arc" && item.child("start") && item.child("end") && item.child("angle")) {
            // The old form (KiCad 5 and before): (start) is the centre, (end) the first point, turned by the angle.
            const Vec2 centre = plain(*item.child("start")), first = plain(*item.child("end"));
            const double sweep = item.child("angle")->number(0) * 3.14159265358979323846 / 180.0;
            const int steps = std::max(4, static_cast<int>(std::ceil(std::abs(sweep) / (3.14159265358979323846 / 16))));
            const double dx = first.x - centre.x, dy = first.y - centre.y;
            Vec2 last = toBoard(first);
            for (int i = 1; i <= steps; ++i) {
                const double a = sweep * i / steps;
                const Vec2 next = toBoard({centre.x + dx * std::cos(a) - dy * std::sin(a), centre.y + dx * std::sin(a) + dy * std::cos(a)});
                pieces.push_back({last, next});
                last = next;
            }
        }
    };
    for (const Node& item : root.items) {
        const std::string& kind = item.head();
        if (kind.rfind("gr_", 0) == 0) {
            const Node* layer = item.child("layer");
            if (layer && layer->value(0) == "Edge.Cuts") outlineOf(item, kind, [](Vec2 p) { return p; });
            continue;  // drawings on the other layers are read once the board has its place
        }
        if ((kind != "footprint" && kind != "module") || !item.child("at")) continue;
        const Node& at = *item.child("at");
        const Vec2 origin = plain(at);
        const double turn = (at.items.size() > 2 ? at.number(2) : 0.0) * 3.14159265358979323846 / 180;
        const double c = std::cos(turn), sn = std::sin(turn);
        for (const Node& drawing : item.items) {
            const std::string& head = drawing.head();
            if (head.rfind("fp_", 0) != 0) continue;
            const Node* layer = drawing.child("layer");
            if (!layer || layer->value(0) != "Edge.Cuts") continue;
            // KiCad turns a footprint counter-clockwise on a sheet whose Y runs down.
            outlineOf(drawing, "gr_" + head.substr(3), [&](Vec2 p) {
                return Vec2{origin.x + p.x * c + p.y * sn, origin.y - p.x * sn + p.y * c};
            });
        }
    }
    const auto& raw = plain;  // from here on, points as the file has them
    // Lines are joined end to end into closed rings.
    const auto near = [](Vec2 p, Vec2 q) { return std::hypot(p.x - q.x, p.y - q.y) < 20'000; };  // 20 µm
    std::vector<char> used(pieces.size(), 0);
    for (std::size_t first = 0; first < pieces.size(); ++first) {
        if (used[first]) continue;
        used[first] = 1;
        std::vector<Vec2> ring = {pieces[first].a, pieces[first].b};
        for (bool grown = true; grown && !near(ring.front(), ring.back());) {
            grown = false;
            for (std::size_t i = 0; i < pieces.size(); ++i) {
                if (used[i]) continue;
                if (near(pieces[i].a, ring.back())) {
                    ring.push_back(pieces[i].b);
                } else if (near(pieces[i].b, ring.back())) {
                    ring.push_back(pieces[i].a);
                } else {
                    continue;
                }
                used[i] = 1;
                grown = true;
                break;
            }
        }
        if (ring.size() >= 4 && near(ring.front(), ring.back())) {
            ring.pop_back();
            closed.push_back(ring);
        } else {
            note("A part of the board outline is not a closed line and was left out.");
        }
    }
    // The largest ring is the board; rings inside it would be cut-outs.
    const auto area = [](const std::vector<Vec2>& ring) {
        double sum = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Vec2 p = ring[i], q = ring[(i + 1) % ring.size()];
            sum += p.x * q.y - q.x * p.y;
        }
        return std::abs(sum) / 2;
    };
    std::sort(closed.begin(), closed.end(), [&](const auto& a, const auto& b) { return area(a) > area(b); });

    // Everything is moved so that the lower left corner of the board is the origin; Y is turned up.
    double minX = 1e300, maxY = -1e300;
    const auto see = [&](Vec2 p) {
        minX = std::min(minX, p.x);
        maxY = std::max(maxY, p.y);
    };
    if (!closed.empty()) {
        for (Vec2 p : closed.front()) see(p);
    } else {
        for (const Node& item : root.items) {
            if ((item.head() == "footprint" || item.head() == "module") && item.child("at")) see(raw(*item.child("at")));
        }
        if (minX > 1e299) minX = 0, maxY = 0;
    }
    const auto place = [&](Vec2 p) { return Point{checkedCoord(p.x - minX), checkedCoord(maxY - p.y)}; };
    if (places) places->minX = minX, places->maxY = maxY;
    // KiCad's grid origin, where the grid of the board runs through.
    if (const Node* setup = root.child("setup")) {
        if (const Node* origin = setup->child("grid_origin")) board.gridOrigin = place(plain(*origin));
        // What the board is built of. KiCad counts the masks into the thickness of the board, ctrlEDA what lies between its faces.
        if (const Node* built = setup->child("stackup")) {
            std::vector<Board::StackLayer> stack;
            for (const Node& item : built->items) {
                if (item.head() != "layer") continue;
                const Node* type = item.child("type");
                const std::string kind = type ? type->value(0) : std::string();
                Board::StackLayer layer;
                layer.copper = kind == "copper";
                if (!layer.copper && kind != "core" && kind != "prepreg" && item.value(0).rfind("dielectric", 0) != 0) continue;
                // A dielectric of several sheets lists them after each other, with "addsublayer" between them.
                struct Sheet { Coord thickness = 0; double epsilon = 4.5, loss = 0, frequency = 0; bool model = false; std::string material; };
                std::vector<Sheet> sheets(1);
                for (const Node& part : item.items) {
                    if (!part.isList) {
                        if (part.text == "addsublayer") sheets.emplace_back();
                        continue;
                    }
                    Sheet& sheet = sheets.back();
                    if (part.head() == "thickness") sheet.thickness = fromMm(part.number(0));
                    else if (part.head() == "epsilon_r") sheet.epsilon = part.number(0);
                    else if (part.head() == "loss_tangent") sheet.loss = std::clamp(part.number(0), 0.0, 1.0);
                    else if (part.head() == "material") sheet.material = part.value(0);
                    else if (part.head() == "spec_frequency") sheet.frequency = std::clamp(part.number(0), 0.0, 1e12);
                    else if (part.head() == "dielectric_model") sheet.model = part.value(0) == "djordjevic_sarkar";
                }
                double permittivity = 0, loss = 0;
                for (const Sheet& sheet : sheets) {
                    layer.thickness += sheet.thickness;
                    permittivity += sheet.epsilon * static_cast<double>(sheet.thickness), loss += sheet.loss * static_cast<double>(sheet.thickness);
                    // KiCad writes no frequency when it is its usual one, 1 GHz.
                    if (sheet.model && layer.measuredAt == 0) layer.measuredAt = sheet.frequency > 0 ? sheet.frequency : 1e9;
                }
                if (layer.copper) {
                    layer.name = board.layerName(static_cast<int>(stack.size()) / 2);
                } else if (layer.thickness > 0) {
                    layer.epsilon = sheets.size() == 1 ? sheets[0].epsilon : permittivity / static_cast<double>(layer.thickness);
                    layer.loss = sheets.size() == 1 ? sheets[0].loss : loss / static_cast<double>(layer.thickness);
                    const std::string& material = sheets[0].material;
                    layer.name = material.empty() || material == "FR4" || material == "Not specified" ? (kind == "prepreg" ? "prepreg" : "core") : material;
                }
                stack.push_back(layer);
            }
            if (stackupProblem(stack, board.copperLayers).empty()) {
                setStackup(board, stack);
                if (board.stackup == defaultStackup(board.copperLayers, board.thickness)) board.stackup.clear();
            } else if (!stack.empty()) {
                note("The build of the board (its stackup) does not fit its layers and was left out.");
            }
        }
        // KiCad 5 and before keep the design rules in the board file (KiCad 6 in the .kicad_pro, read
        // by importKicadProject): the smallest track, via and drill, the micro vias.
        const auto mm = [&](const char* name, Coord& into) {
            if (const Node* rule = setup->child(name); rule && !rule->value(0).empty()) into = fromMm(rule->number(0));
        };
        mm("trace_min", board.rules.minTrackWidth);
        mm("via_min_size", board.rules.minViaDiameter);
        mm("via_min_drill", board.rules.minViaDrill);
        mm("via_min_drill", board.rules.minHole);
        mm("edge_clearance", board.rules.edgeClearance);
        mm("hole_to_hole_min", board.rules.holeToHole);
        // The openings of the mask and of the stencil against the pads: KiCad's own default is none at all.
        board.rules.maskExpansion = 0, board.rules.pasteShrink = 0, board.rules.maskBridge = 0;
        mm("pad_to_mask_clearance", board.rules.maskExpansion);
        mm("solder_mask_min_width", board.rules.maskBridge);
        mm("pad_to_paste_clearance", board.rules.pasteShrink);
        board.rules.pasteShrink = -board.rules.pasteShrink;
        if (const Node* ratio = setup->child("pad_to_paste_clearance_ratio"); ratio && ratio->number(0) != 0) {
            note("The stencil openings KiCad makes by a part of the pad's size were left out; set them in the board setup.");
        }
        if (const Node* micro = setup->child("uvias_allowed"); micro && micro->value(0) == "yes") {
            mm("uvia_size", board.rules.microViaDiameter);
            mm("uvia_drill", board.rules.microViaDrill);
        }
        board.rules.maskBridgesInParts = setup->child("allow_soldermask_bridges_in_footprints") && setup->child("allow_soldermask_bridges_in_footprints")->value(0) == "yes";
        // Vias under the mask: (tenting front back), (tenting (front yes) (back yes)), before KiCad 9 a setting of the plot.
        if (const Node* tenting = setup->child("tenting")) {
            const Node* front = tenting->child("front");
            board.rules.viasCovered = front ? front->value(0) != "no" && front->value(0) != "none" : std::any_of(tenting->items.begin() + 1, tenting->items.end(), [](const Node& n) { return !n.isList && n.text == "front"; });
        } else if (const Node* plot = setup->child("pcbplotparams"); plot && plot->child("viasonmask")) {
            board.rules.viasCovered = plot->child("viasonmask")->value(0) != "true" && plot->child("viasonmask")->value(0) != "yes";
        }
        if (board.rules.minViaDiameter > 0 && board.rules.minViaDrill > 0) {
            board.rules.minAnnularRing = std::min(board.rules.minAnnularRing, (board.rules.minViaDiameter - board.rules.minViaDrill) / 2);
        }
    }
    // KiCad 5: (net_class Default "..." (clearance 0.2) (trace_width 0.25) (via_dia 0.8) (via_drill 0.4) (add_net X)...).
    for (const Node& item : root.items) {
        if (item.head() != "net_class") continue;
        const auto mm = [&](const char* name) { const Node* n = item.child(name); return n && !n->value(0).empty() ? fromMm(n->number(0)) : Coord{0}; };
        if (item.value(0) == "Default") {
            if (mm("clearance") > 0) board.rules.clearance = mm("clearance");
            if (mm("trace_width") > 0) board.rules.trackWidth = mm("trace_width");
            if (mm("via_dia") > 0) board.rules.viaDiameter = mm("via_dia");
            if (mm("via_drill") > 0) board.rules.viaDrill = mm("via_drill");
            continue;
        }
        NetClass netClass;
        netClass.name = item.value(0);
        netClass.clearance = mm("clearance");
        netClass.trackWidth = mm("trace_width");
        netClass.viaDiameter = mm("via_dia");
        netClass.viaDrill = mm("via_drill");
        for (const Node& add : item.items) {
            if (add.head() == "add_net" && !add.value(0).empty()) netClass.patterns.push_back(add.value(0));
        }
        if (!netClass.patterns.empty()) board.rules.classes.push_back(netClass);
    }
    board.outline.clear();
    if (!closed.empty()) {
        for (Vec2 p : closed.front()) board.outline.push_back(place(p));
    } else {
        note("The board has no outline on Edge.Cuts.");
    }
    // The rings inside the board are openings cut through it.
    board.cutouts.clear();
    for (std::size_t ring = 1; ring < closed.size(); ++ring) {
        std::vector<Point> cutout;
        for (Vec2 p : closed[ring]) cutout.push_back(place(p));
        if (cutout.size() >= 3) board.cutouts.push_back(cutout);
    }

    // What is drawn on the board outside the footprints, on every layer that is not copper: the
    // silkscreen, the fabrication and user layers, comments. The footprint reader knows these
    // shapes as fp_...; the same shapes on a board are gr_...
    {
        Node shapes;
        shapes.isList = true;
        std::vector<Node> drawn;
        for (const Node& item : root.items) for (Node& one : plainItems(item, "gr_")) if (one.head().rfind("gr_", 0) == 0) drawn.push_back(std::move(one));
        for (const Node& item : drawn) {
            const std::string& kind = item.head();
            // KiCad 9 draws a shape on copper and its mask in one: (layers "F.Cu" "F.Mask"), as gold fingers are.
            std::vector<std::string> on;
            for (const char* which : {"layer", "layers"}) {
                if (const Node* named = item.child(which)) {
                    for (std::size_t i = 1; i < named->items.size(); ++i) if (!named->items[i].isList) on.push_back(named->items[i].text);
                }
            }
            for (const std::string& name : on) {
                if ((name == "Edge.Cuts" && kind != "gr_text") || name == "knockout") continue;
                Node copy = item;
                copy.items[0].text = "fp_" + kind.substr(3);
                for (Node& child : copy.items) {
                    if (child.head() != "layer" && child.head() != "layers") continue;
                    child.items.resize(2);
                    child.items[0].text = "layer", child.items[1].text = name;
                }
                if (name.rfind("User.", 0) == 0) {
                    // The maker's own layers are one here, always seen: an area filled on them would hide the board.
                    std::erase_if(copy.items, [](const Node& child) { return child.head() == "fill"; });
                    Node fill, word, no;
                    fill.isList = true;
                    word.text = "fill", no.text = "no";
                    fill.items = {word, no};
                    copy.items.push_back(fill);
                }
                if (kind == "gr_text") {
                    // (gr_text "words" ...) reads like (fp_text user "words" ...).
                    Node user;
                    user.text = "user";
                    copy.items.insert(copy.items.begin() + 1, user);
                }
                shapes.items.push_back(copy);
            }
        }
        // readFootprintGraphics turned Y up around the origin; here the origin is the board's corner.
        const auto moved = [&](Point p) { return place(Vec2{static_cast<double>(p.x), -static_cast<double>(p.y)}); };
        const auto settle = [&](FootprintGraphic& graphic) {
            graphic.a = moved(graphic.a);
            graphic.b = moved(graphic.b);
            for (Point& p : graphic.points) p = moved(p);
        };
        Node others;
        others.isList = true;
        for (Node& item : shapes.items) {
            Node* layer = nullptr;
            for (Node& child : item.items) {
                if (child.head() == "layer") layer = &child;
            }
            const std::string name = layer->value(0);
            if (!isCopper(name)) {
                others.items.push_back(item);
                continue;
            }
            // Drawn in copper: lines and letters become tracks of no net, so they are etched and checked like any copper.
            const int copperLayer = layerOf(name);
            layer->items[1].text = copperLayer == board.copperLayers - 1 ? "B.SilkS" : "F.SilkS";  // read as a drawing first
            Node one;
            one.isList = true;
            one.items.push_back(item);
            Footprint read;
            readFootprintGraphics(one, read);
            for (FootprintGraphic& graphic : read.graphics) {
                settle(graphic);
                Track track;
                track.net = netOf(item);
                track.drawing = track.net == 0;
                track.layer = copperLayer;
                track.width = graphic.width > 0 ? graphic.width : fromMm(0.15);
                const auto lay = [&](Point a, Point b, Coord bow = 0) {
                    if (a == b) return;
                    track.a = a;
                    track.b = b;
                    track.bow = bow;
                    board.tracks.push_back(track);
                };
                if (graphic.kind == FootprintGraphic::Kind::Line) {
                    lay(graphic.a, graphic.b);
                } else if (graphic.kind == FootprintGraphic::Kind::Arc) {
                    lay(graphic.a, graphic.b, graphic.radius);
                } else if (graphic.kind == FootprintGraphic::Kind::Circle && !graphic.filled) {
                    // A ring is two arcs, half of it each.
                    const Point left{graphic.a.x - graphic.radius, graphic.a.y}, right{graphic.a.x + graphic.radius, graphic.a.y};
                    lay(left, right, graphic.radius);
                    lay(right, left, graphic.radius);
                } else if (graphic.kind == FootprintGraphic::Kind::Text) {
                    PlacedGraphic placed;
                    placed.graphic = &graphic;
                    placed.back = graphic.back;
                    placed.points = {graphic.a};
                    placed.text = boardText(board, graphic.text);
                    placed.rotation = graphic.rotation;
                    track.width = textPenWidth(graphic);
                    for (const auto& [from, to] : placedTextStrokes(placed)) lay(from, to);
                } else if (graphic.kind == FootprintGraphic::Kind::Polygon && !graphic.filled) {
                    for (std::size_t i = 0; i < graphic.points.size(); ++i) lay(graphic.points[i], graphic.points[(i + 1) % graphic.points.size()]);
                } else {
                    // A filled shape in copper: copper of its outline, of the net the shape names (or of
                    // none), drawn as it is - no clearance cut from it, as in KiCad.
                    Zone pour;
                    pour.layer = copperLayer;
                    pour.net = netOf(item);
                    pour.padConnection = Zone::PadConnection::Solid;
                    pour.minWidth = fromMm(0.1);
                    pour.keepIslands = true;  // it stands where it was drawn, joined to something or not
                    pour.solid = true;
                    if (graphic.kind == FootprintGraphic::Kind::Polygon) {
                        pour.outline = graphic.points;
                    } else if (graphic.kind == FootprintGraphic::Kind::Circle) {
                        const double radius = static_cast<double>(graphic.radius) + static_cast<double>(graphic.width) / 2;
                        for (int i = 0; i < 48; ++i) {
                            const double angle = i * 3.14159265358979323846 / 24;
                            pour.outline.push_back({graphic.a.x + toCoord(radius * std::cos(angle)),
                                                    graphic.a.y + toCoord(radius * std::sin(angle))});
                        }
                    }
                    if (pour.outline.size() >= 3) {
                        board.zones.push_back(pour);
                        if (report) ++report->zones;
                        note("Filled shapes drawn in copper outside the footprints became copper of their outline, drawn as it is.");
                    }
                }
            }
        }
        for (const Node& one : others.items) {
            Node alone;
            alone.isList = true;
            alone.items = {one};
            Footprint sheet;
            readFootprintGraphics(alone, sheet);
            const std::size_t first = board.drawings.size();
            for (FootprintGraphic graphic : sheet.graphics) {
                settle(graphic);
                board.drawings.push_back(graphic);
            }
            if (const std::string id = idOf(one); !id.empty()) numbered[id] = {5, first, board.drawings.size()};
        }
    }

    // Barcodes keep what they say and are drawn anew from it.
    for (const Node& item : root.items) {
        if (item.head() != "barcode" || !item.child("at") || !item.child("size") || !item.child("text") || !item.child("layer")) continue;
        Barcode code;
        if (!parseDrawLayer(item.child("layer")->value(0), code.layer, code.back)) {
            note("A barcode in copper was left out: here they are drawn on the other layers.");
            continue;
        }
        const std::string type = item.child("type") ? item.child("type")->value(0) : "qr", level = item.child("ecc_level") ? item.child("ecc_level")->value(0) : "L";
        if (!barcodeKindNamed(type == "microqr" ? "qr" : type, code.kind)) continue;
        if (type == "microqr") note("A Micro QR code became a QR code.");
        code.errorLevel = level == "H" ? 3 : level == "Q" ? 2 : level == "M" ? 1 : 0;
        code.text = item.child("text")->value(0);
        code.width = fromMm(item.child("size")->number(0));
        code.height = fromMm(item.child("size")->number(1));
        if (item.child("text_height")) code.textSize = fromMm(item.child("text_height")->number(0));
        code.showText = !item.child("hide") || item.child("hide")->value(0) != "yes";
        code.inverted = item.child("knockout") && item.child("knockout")->value(0) == "yes";
        try {
            addBarcode(board, code, place(plain(*item.child("at"))), item.child("at")->number(2));
        } catch (const std::exception& error) {
            note(std::string("A barcode was left out: ") + error.what());
        }
    }

    const auto counts = [&] { return std::array<std::size_t, 5>{board.footprints.size(), board.tracks.size(), board.vias.size(), board.zones.size(), board.keepouts.size()}; };
    std::array<std::size_t, 5> were = counts();
    const Node* last = nullptr;
    const auto number = [&] {   // what came of the item before
        const std::array<std::size_t, 5> are = counts();
        if (const std::string id = last ? idOf(*last) : std::string(); !id.empty()) {
            for (int k = 0; k < 5; ++k) if (are[static_cast<std::size_t>(k)] > were[static_cast<std::size_t>(k)]) numbered[id] = {k, were[static_cast<std::size_t>(k)], are[static_cast<std::size_t>(k)]};
        }
        were = are;
    };
    for (const Node& item : root.items) {
        const std::string& kind = item.head();
        number(), last = &item;
        if ((kind == "footprint" || kind == "module") && item.child("at")) {
            const bool back = item.child("layer") && item.child("layer")->value(0) == "B.Cu";
            FurtherParts furtherParts;
            Footprint part = footprintFromNode(item, back, item.child("at")->number(2), &furtherParts);
            if (back) {
                for (Pad& pad : part.pads) {
                    std::map<int, PadForm> turned;
                    for (auto& [layer, form] : pad.forms) turned[layer > 0 ? board.copperLayers - 1 - layer : layer] = std::move(form);
                    pad.forms = std::move(turned);
                }
            }
            part.name = afterColon(item.value(0));
            const Node& at = *item.child("at");
            part.position = place(raw(at));
            part.rotation = at.number(2);
            part.side = back ? Side::Back : Side::Front;
            part.locked = isLocked(item);
            for (const Node& property : item.items) {
                if (property.head() == "property" && property.value(0) == "Reference") part.reference = property.value(1);
                if (property.head() == "property" && property.value(0) == "Value") part.value = property.value(1);
                if (property.head() == "property" && !property.value(1).empty() && property.value(1) != "~" && property.value(1) != "-") {
                    // What else is said of the part, under the names the schematic has.
                    static const std::set<std::string> others = {"Reference", "Value", "Footprint", "ki_fp_filters", "ki_locked", "ki_keywords", "Sheetname", "Sheetfile", "exclude_from_bom", "exclude_from_board", "dnp"};
                    if (!others.count(property.value(0))) {
                        const std::string key = symbolFieldName(property.value(0));
                        part.fields[key] = property.value(1), part.schematicFields.insert(key);
                    }
                }
                if (property.head() == "fp_text" && property.value(0) == "reference") part.reference = property.value(1);
                if (property.head() == "fp_text" && property.value(0) == "value") part.value = property.value(1);
                if (property.head() == "attr") {
                    part.doNotPlace = std::any_of(property.items.begin(), property.items.end(), [](const Node& n) { return !n.isList && n.text == "dnp"; });
                }
            }
            // The pads: in a board file their angle is that on the board, and a part on the back is written mirrored.
            std::size_t next = 0;
            for (const Node& padNode : item.items) {
                if (padNode.head() != "pad" || next >= part.pads.size()) continue;
                // footprintFromNode leaves out the pads it cannot keep, in the same order.
                Pad& pad = part.pads[next];
                const Node* padAt = padNode.child("at");
                Point written = padAt ? Point{fromMm(padAt->number(0)), -fromMm(padAt->number(1))} : Point{};
                if (padAt && pad.drill <= 0) written = shiftedPlace(padNode, written, item.child("at")->number(2));   // its copper is beside its place
                if (pad.name != padNode.value(0) || !padAt || !(pad.offset == written)) {
                    continue;
                }
                ++next;
                pad.net = netOf(padNode);
                if (const Node* type = padNode.child("pintype"); type && type->value(0).rfind("free", 0) == 0) freePads.emplace_back(board.footprints.size(), next - 1);
                const double onBoard = padAt->number(2);
                pad.rotation = back ? part.rotation - onBoard : onBoard - part.rotation;
                if (back) for (Point& p : pad.outline) p.x = -p.x;
                if (back) pad.offset.x = -pad.offset.x;  // the file has it as it lies on the board; here a part on the back is mirrored left to right when placed
            }
            addFurtherParts(part, furtherParts, back);
            if (back) {
                for (FootprintGraphic& graphic : part.graphics) {
                    graphic.back = !graphic.back;
                    graphic.a = {-graphic.a.x, graphic.a.y};
                    graphic.b = {-graphic.b.x, graphic.b.y};
                    if (graphic.kind == FootprintGraphic::Kind::Arc) graphic.radius = -graphic.radius;  // mirrored, it bows the other way
                    for (Point& p : graphic.points) p = {-p.x, p.y};
                }
            }
            for (FootprintGraphic& graphic : part.graphics) {
                if (graphic.kind == FootprintGraphic::Kind::Text) graphic.rotation -= part.rotation;  // written as it stands on the board
            }
            // The 3D model the footprint names and how it sits: read later from the libraries or from KiCad's
            // model folders (step::kicadModels), as a part on the back turned half round as its pads are.
            for (const Node& model : item.items) {
                if (model.head() != "model" || model.value(0).empty()) continue;
                const Node* hide = model.child("hide");   // (model "..." hide ...) or (hide yes)
                if ((hide && hide->value(0) != "no") || std::any_of(model.items.begin() + 2, model.items.end(), [](const Node& n) { return !n.isList && n.text == "hide"; })) continue;
                ModelPlacement placement;
                const auto three = [&](const char* name, double* into) {
                    const Node* group = model.child(name);
                    const Node* xyz = group ? group->child("xyz") : nullptr;
                    if (xyz) {
                        for (std::size_t i = 0; i < 3; ++i) into[i] = xyz->number(i);
                    }
                };
                three("offset", placement.offset);
                three("rotate", placement.rotate);
                three("scale", placement.scale);
                if (part.modelName.empty()) part.modelName = model.value(0), part.modelPlacement = placement;
                else part.furtherModels.push_back({model.value(0), placement});
            }
            if (places) {
                for (const char* number : {"uuid", "tstamp"}) {
                    if (const Node* own = item.child(number)) places->footprints[own->value(0)] = board.footprints.size();
                }
            }
            board.footprints.push_back(part);
            if (report) ++report->footprints;
        } else if (kind == "segment" && item.child("start") && item.child("end")) {
            Track track;
            track.net = netOf(item);
            track.layer = copperLayerOf(item);
            track.a = place(raw(*item.child("start")));
            track.b = place(raw(*item.child("end")));
            track.locked = isLocked(item);
            track.width = item.child("width") ? fromMm(item.child("width")->number(0)) : fromMm(0.25);
            board.tracks.push_back(track);
            openOver(item, track);
            if (report) ++report->tracks;
        } else if (kind == "arc" && item.child("start") && item.child("mid") && item.child("end")) {
            Track track;
            track.net = netOf(item);
            track.layer = copperLayerOf(item);
            track.width = item.child("width") ? fromMm(item.child("width")->number(0)) : fromMm(0.25);
            track.locked = isLocked(item);
            // One track that is an arc, as KiCad has it: from its start to its end through its middle.
            track.a = place(raw(*item.child("start")));
            track.b = place(raw(*item.child("end")));
            track.bow = arcBow(track.a, track.b, place(raw(*item.child("mid"))));
            if (track.a == track.b) {
                // A whole circle cannot be one arc: it is two halves.
                for (const auto& [from, to] : arcChords(track.a, place(raw(*item.child("mid"))), track.b)) {
                    Track piece = track;
                    piece.bow = 0;
                    piece.a = from;
                    piece.b = to;
                    board.tracks.push_back(piece);
                }
            } else {
                board.tracks.push_back(track);
                openOver(item, track);
            }
            if (report) ++report->tracks;
        } else if (kind == "via" && item.child("at")) {
            Via via;
            via.net = netOf(item);
            via.position = place(raw(*item.child("at")));
            via.locked = isLocked(item);
            via.diameter = item.child("size") ? fromMm(item.child("size")->number(0)) : fromMm(0.6);
            via.drill = item.child("drill") ? fromMm(item.child("drill")->number(0)) : fromMm(0.3);
            if (const Node* layers = item.child("layers"); layers && layers->items.size() >= 3) {
                // A blind, buried or micro via says the two layers it joins.
                const int from = layerOf(layers->items[1].text), to = layerOf(layers->items[2].text);
                if (from != to) setViaLayers(board, via, from, to);
            }
            via.innerWhereUsed = onlyUsedInner(item);
            if (const Node* stack = item.child("padstack")) {
                for (const Node& layer : stack->items) {
                    if (!layer.isList || layer.head() != "layer" || !layer.child("size")) continue;
                    const std::string& on = layer.value(0);
                    const int key = on == "Inner" ? kInnerForms : on == "B.Cu" ? kFarForm : on.rfind("In", 0) == 0 ? std::atoi(on.c_str() + 2) : 0;
                    if (const Coord size = fromMm(layer.child("size")->number(0)); key != 0 && size != via.diameter) via.sizes[key] = size;
                }
            }
            board.vias.push_back(via);
            if (report) ++report->vias;
        } else if (kind == "zone" && item.child("polygon") && item.child("polygon")->child("pts")) {
            std::vector<Point> outline;
            for (const Node& point : item.child("polygon")->child("pts")->items) {
                if (point.head() == "xy") outline.push_back(place(raw(point)));
            }
            if (outline.size() < 3) continue;
            // KiCad keeps every teardrop as a zone of its own and makes them anew when the board changes; so are ours,
            // out of tracks. As pours they would fill the list of pours and stay behind when a track goes.
            if (const Node* attributes = item.child("attr"); attributes && attributes->child("teardrop")) {
                board.teardrops = true;
                continue;
            }
            std::vector<std::string> layers;
            if (const Node* layer = item.child("layer")) layers.push_back(layer->value(0));
            if (const Node* several = item.child("layers")) {
                for (std::size_t i = 1; i < several->items.size(); ++i) layers.push_back(several->items[i].text);
            }
            const bool everyLayer = std::any_of(layers.begin(), layers.end(), [](const std::string& l) { return l == "*.Cu" || l == "F&B.Cu"; });
            if (const Node* rules = item.child("keepout")) {
                Keepout keepout{everyLayer || layers.size() != 1 ? -1 : layerOf(layers.front()), outline};
                // What it forbids: (tracks not_allowed) (vias not_allowed) (copperpour not_allowed) (footprints not_allowed).
                const auto forbids = [&](const char* what, bool otherwise) {
                    const Node* flag = rules->child(what);
                    return flag ? flag->value(0) == "not_allowed" : otherwise;
                };
                keepout.tracks = forbids("tracks", true);
                keepout.vias = forbids("vias", true);
                const bool pour = forbids("copperpour", true);
                keepout.copper = keepout.tracks || keepout.vias || pour;
                keepout.parts = forbids("footprints", false);
                // An area with a name is what rules with conditions speak of: insideArea('Conformal').
                if (const Node* name = item.child("name"); name && !name->value(0).empty()) {
                    RuleArea area;
                    area.name = name->value(0);
                    area.layer = keepout.layer;
                    area.outline = outline;
                    board.ruleAreas.push_back(area);
                }
                if (!keepout.copper && !keepout.parts) continue;   // forbids nothing we keep
                if (!keepout.copper) keepout.tracks = keepout.vias = true;
                board.keepouts.push_back(keepout);
                continue;
            }
            Zone zone;
            zone.net = netOf(item);
            zone.outline = outline;
            if (const Node* thickness = item.child("min_thickness")) zone.minWidth = std::max<Coord>(fromMm(0.1), fromMm(thickness->number(0)));
            zone.padConnection = Zone::PadConnection::Thermal;
            if (const Node* connect = item.child("connect_pads")) {
                if (connect->value(0) == "yes") zone.padConnection = Zone::PadConnection::Solid;
                if (connect->value(0) == "no") zone.padConnection = Zone::PadConnection::None;
                if (const Node* gap = connect->child("clearance")) zone.clearance = std::max<Coord>(0, fromMm(gap->number(0)));
            }
            if (const Node* priority = item.child("priority")) zone.priority = static_cast<int>(priority->number(0));
            if (const Node* name = item.child("name")) zone.name = name->value(0);
            if (const Node* fill = item.child("fill")) {
                if (const Node* gap = fill->child("thermal_gap")) zone.thermalGap = fromMm(gap->number(0));
                if (const Node* spoke = fill->child("thermal_bridge_width")) zone.spokeWidth = fromMm(spoke->number(0));
                if (const Node* mode = fill->child("mode"); mode && mode->value(0) == "hatch") {
                    zone.hatched = true;
                    if (const Node* width = fill->child("hatch_thickness")) zone.hatchWidth = std::max<Coord>(zone.minWidth, fromMm(width->number(0)));
                    if (const Node* gap = fill->child("hatch_gap")) zone.hatchGap = std::max<Coord>(fromMm(0.1), fromMm(gap->number(0)));
                    if (const Node* angle = fill->child("hatch_orientation")) zone.hatchAngle = angle->number(0);
                }
            }
            for (const std::string& layer : layers) {
                if (!isCopper(layer) || layer == "*.Cu" || layer == "F&B.Cu") continue;
                zone.layer = layerOf(layer);
                board.zones.push_back(zone);
                if (report) ++report->zones;
            }
            if (everyLayer) {
                for (int layer = 0; layer < board.copperLayers; ++layer) {
                    zone.layer = layer;
                    board.zones.push_back(zone);
                    if (report) ++report->zones;
                }
            }
        }
    }
    number();
    // Groups, and groups in groups.
    {
        std::map<std::string, int> groups;
        int free = board.freeGroup();
        for (const Node& item : root.items) if (item.head() == "group" && !idOf(item).empty() && item.child("members")) groups[idOf(item)] = free++;
        for (const Node& item : root.items) {
            const auto group = item.head() == "group" ? groups.find(idOf(item)) : groups.end();
            if (group == groups.end()) continue;
            const Node& members = *item.child("members");
            for (std::size_t i = 0; i + 1 < members.items.size(); ++i) {
                if (const auto inner = groups.find(members.value(i)); inner != groups.end()) board.groupParents[inner->second] = group->second;
                const auto found = numbered.find(members.value(i));
                if (found == numbered.end()) continue;
                for (std::size_t k = found->second.first; k < found->second.last; ++k) {
                    switch (found->second.kind) {
                        case 0: board.footprints[k].group = group->second; break;
                        case 1: board.tracks[k].group = group->second; break;
                        case 2: board.vias[k].group = group->second; break;
                        case 3: board.zones[k].group = group->second; break;
                        case 4: board.keepouts[k].group = group->second; break;
                        default: board.drawings[k].group = group->second; break;
                    }
                }
            }
        }
    }
    if (const Node* title = root.child("title_block")) {
        if (const Node* name = title->child("title")) {
            if (!name->value(0).empty()) board.name = name->value(0);
        }
    }
    // Pads of one footprint with the same number are one pin: a mounting hole with a ring of small holes round
    // it, its pads all "1", only one of them given the net in the file. KiCad's netlist gives the net to all;
    // so here, or the others are copper of no net on that net's copper.
    for (Footprint& footprint : board.footprints) {
        std::map<std::string, int> netOf;
        for (const Pad& pad : footprint.pads) {
            if (!pad.name.empty() && pad.net > 0) netOf.emplace(pad.name, pad.net);
        }
        for (Pad& pad : footprint.pads) {
            if (pad.net != 0 || pad.name.empty() || pad.type == PadType::Mechanical) continue;
            if (const auto found = netOf.find(pad.name); found != netOf.end()) pad.net = found->second;
        }
    }
    // A pin that is free inside its part (pintype "free") takes the net of the copper that reaches it.
    if (!freePads.empty()) {
        const std::vector<CopperItem> copperThere = collectCopper(board);
        for (const auto& [f, p] : freePads) {
            Pad& pad = board.footprints[f].pads[p];
            if (pad.net != 0 && board.nets[static_cast<std::size_t>(pad.net)].name.find("unconnected-(") == std::string::npos) continue;
            std::set<int> nets;
            for (const CopperItem& mine : copperThere) {
                if (mine.kind != CopperItem::Kind::Pad || mine.index != static_cast<int>(f) || mine.padIndex != static_cast<int>(p)) continue;
                for (const CopperItem& other : copperThere) {
                    if (&other != &mine && other.net > 0 && other.net != pad.net && other.kind != CopperItem::Kind::Zone && mine.sharesLayer(other) && distance(mine.shape, other.shape) <= 0) nets.insert(other.net);
                }
            }
            if (nets.size() == 1) pad.net = *nets.begin();
        }
    }
    if (board.teardrops) {
        addTeardrops(board);
        note("Teardrops were laid anew.");
    }
    fillZones(board);

    // Chains of nets; their ends are pads, named by number.
    if (const Node* chains = root.child("net_chains")) {
        std::map<std::string, std::string> pads;
        for (const Node& part : root.items) {
            if (part.head() != "footprint" && part.head() != "module") continue;
            std::string reference;
            for (const Node& property : part.items) if (property.head() == "property" && property.value(0) == "Reference") reference = property.value(1);
            for (const Node& pad : part.items) {
                if (pad.head() != "pad") continue;
                for (const char* key : {"uuid", "tstamp"}) if (const Node* id = pad.child(key)) pads[id->value(0)] = reference + "." + pad.value(0);
            }
        }
        for (const Node& one : chains->items) {
            if (one.head() != "net_chain" || !one.child("name")) continue;
            NetChain chain;
            chain.name = one.child("name")->value(0);
            if (const Node* members = one.child("members")) for (const Node& net : members->items) if (net.head() == "net" && board.findNet(net.value(0)) > 0) chain.nets.push_back(net.value(0));
            for (const Node& end : one.items) {
                if (end.head() != "terminal_pad" || !pads.count(end.value(0))) continue;
                (chain.from.empty() ? chain.from : chain.to) = pads[end.value(0)];
            }
            if (!chain.nets.empty()) board.rules.netChains.push_back(std::move(chain));
        }
    }
}

namespace {

// The design rules of a KiCad 6 project and later, in its .kicad_pro (JSON): the board's smallest
// sizes and the net classes - Default for the board, the others with the nets they hold.
void readKicadProjectRules(const std::string& text, Board& board, KicadProjectReport* report, const KicadPlaces& places) {
    nlohmann::json project;
    try {
        project = nlohmann::json::parse(text);
    } catch (const std::exception&) {
        if (report) report->notes.push_back("The .kicad_pro could not be read; the board has the design rules of ctrlEDA.");
        return;
    }
    const auto mm = [](const nlohmann::json& from, const char* name, Coord& into) {
        if (from.is_object() && from.contains(name) && from[name].is_number()) into = fromMm(from[name].get<double>());
    };
    Rules& rules = board.rules;
    const nlohmann::json design = project.contains("board") ? project["board"].value("design_settings", nlohmann::json::object()) : nlohmann::json::object();
    const nlohmann::json limits = design.value("rules", nlohmann::json::object());
    Coord smallestClearance = 0;
    mm(limits, "min_clearance", smallestClearance);
    mm(limits, "min_track_width", rules.minTrackWidth);
    mm(limits, "min_via_diameter", rules.minViaDiameter);
    mm(limits, "min_via_annular_width", rules.minAnnularRing);
    mm(limits, "min_through_hole_diameter", rules.minHole);
    mm(limits, "min_through_hole_diameter", rules.minViaDrill);
    mm(limits, "min_hole_to_hole", rules.holeToHole);
    mm(limits, "min_hole_clearance", rules.holeClearance);
    mm(limits, "min_copper_edge_clearance", rules.edgeClearance);
    mm(limits, "min_silk_clearance", rules.silkClearance);
    mm(limits, "solder_mask_to_copper_clearance", rules.maskToCopper);
    if (places.microVias) {
        mm(limits, "min_microvia_diameter", rules.microViaDiameter);
        mm(limits, "min_microvia_drill", rules.microViaDrill);
    }
    // KiCad looks at the lengths of a pair only where a rule asks for it.
    rules.diffPairSkew = 0;

    // How heavy each finding is to the maker of the board, and what he looked at and found in order.
    mm(limits, "min_connection", rules.minConnection);
    mm(limits, "min_text_height", rules.minTextHeight);
    mm(limits, "min_text_thickness", rules.minTextPen);
    mm(limits, "min_silk_line_width", rules.minTextPen);   // as KiCad 10 calls it
    if (limits.contains("min_resolved_spokes") && limits["min_resolved_spokes"].is_number()) rules.minSpokes = std::clamp(limits["min_resolved_spokes"].get<int>(), 0, 4);
    // The same of the electrical check of the schematic.
    const nlohmann::json erc = project.contains("erc") && project["erc"].is_object() ? project["erc"].value("rule_severities", nlohmann::json::object()) : nlohmann::json::object();
    for (const auto& [kicad, ours] : kicad::kSchematicChecks) {
        if (!erc.is_object() || !erc.contains(kicad) || !erc[kicad].is_string()) continue;
        const std::string weight = erc[kicad].get<std::string>();
        rules.severity[ours] = weight == "error" ? Severity::Error : weight == "ignore" ? Severity::Ignore : Severity::Warning;
    }
    // Classes of parts; one with several conditions of which any will do is several of one name here.
    if (project.contains("component_class_settings") && project["component_class_settings"].is_object()) {
        const nlohmann::json& settings = project["component_class_settings"];
        if (settings.contains("sheet_component_classes") && settings["sheet_component_classes"].is_object()) rules.sheetsAreClasses = settings["sheet_component_classes"].value("enabled", false);
        for (const nlohmann::json& entry : settings.value("assignments", nlohmann::json::array())) {
            if (!entry.is_object() || !entry.contains("component_class") || !entry["component_class"].is_string()) continue;
            const bool any = entry.contains("conditions_operator") && entry["conditions_operator"].is_string() && entry["conditions_operator"] == "ANY";
            const PartClass empty{entry["component_class"].get<std::string>(), {}, {}, {}, {}, {}, {}, {}};
            PartClass all = empty;
            bool said = false;
            const nlohmann::json conditions = entry.value("conditions", nlohmann::json::object());
            if (conditions.is_object()) for (const auto& [key, content] : conditions.items()) {
                const std::string type = key.substr(0, key.find('-'));
                const auto of = [&](const char* name) { return content.is_object() && content.contains(name) && content[name].is_string() ? content[name].get<std::string>() : std::string(); };
                const std::string first = of("primary"), second = of("secondary");
                PartClass one = empty;
                PartClass& into = any ? one : all;
                const auto also = [&](const std::string& condition) { into.condition = into.condition.empty() ? condition : "(" + into.condition + ") && (" + condition + ")"; };
                if (first.empty()) continue;
                if (type == "REFERENCE") into.references = first;
                else if (type == "FOOTPRINT") into.footprint = first.substr(first.find(':') == std::string::npos ? 0 : first.find(':') + 1);
                else if (type == "SIDE") into.side = first == "Front" ? "front" : first == "Back" ? "back" : "";
                else if (type == "ROTATION") into.rotation = first == "Any" ? "" : first;
                else if (type == "FOOTPRINT_FIELD") also("A.getField('" + first + "') == '" + second + "'");
                else if (type == "CUSTOM") also(first);
                else if (type == "SHEET_NAME") also("A.memberOfSheet('" + first + "')");
                else continue;
                said = true;
                if (any) rules.partClasses.push_back(one);
            }
            if (!any || !said) rules.partClasses.push_back(all);
        }
    }
    // The table of pins that do not go together: 0 fine, 1 a warning, 2 an error, for every two of KiCad's twelve types.
    if (project.contains("erc") && project["erc"].is_object() && project["erc"].contains("pin_map") && project["erc"]["pin_map"].is_array()) {
        const nlohmann::json& table = project["erc"]["pin_map"];
        for (const auto& [i, a] : kicad::kPinTypes) for (const auto& [j, b] : kicad::kPinTypes) {
            const std::size_t row = static_cast<std::size_t>(i), column = static_cast<std::size_t>(j);
            if (j < i || row >= table.size() || !table[row].is_array() || column >= table[row].size() || !table[row][column].is_number_integer()) continue;
            const int said = table[row][column].get<int>();   // only what was changed there: the usual weights differ a little from ours
            if (said != kicad::kPinPairs[i][j] && said >= 0 && said <= 2) setPinPairWeight(rules.pinPairs, a, b, said == 2 ? Severity::Error : said == 1 ? Severity::Warning : Severity::Ignore);
        }
    }
    const nlohmann::json weights = design.value("rule_severities", nlohmann::json::object());
    int silent = 0;
    for (const auto& [kicad, ours] : kicad::kBoardChecks) {
        if (!weights.is_object() || !weights.contains(kicad) || !weights[kicad].is_string()) continue;
        const std::string weight = weights[kicad].get<std::string>();
        if (weight == "error") rules.severity[ours] = Severity::Error;
        else if (weight == "warning") rules.severity[ours] = Severity::Warning;
        else if (weight == "ignore") rules.severity[ours] = Severity::Ignore, ++silent;
    }
    if (silent > 0 && report) report->notes.push_back("Checks that the KiCad project ignores are ignored here too: " + std::to_string(silent) + ".");
    // "courtyards_overlap|x|y|footprint|footprint": the two footprints say where our finding stands; the end of a track
    // is a place of its own. The others are found elsewhere by our check, and are reported again.
    int left = 0;
    for (const nlohmann::json& entry : design.value("drc_exclusions", nlohmann::json::array())) {
        const nlohmann::json& words = entry.is_array() && !entry.empty() ? entry[0] : entry;
        if (!words.is_string()) continue;
        std::vector<std::string> parts;
        std::istringstream line(words.get<std::string>());
        for (std::string part; std::getline(line, part, '|');) parts.push_back(part);
        if (parts.size() < 5) continue;
        const auto a = places.footprints.find(parts[3]), b = places.footprints.find(parts[4]);
        if (parts[0] == "courtyards_overlap" && a != places.footprints.end() && b != places.footprints.end()) {
            const Point p = board.footprints[a->second].position, q = board.footprints[b->second].position;
            rules.excluded.push_back({"courtyard_overlap", {(p.x + q.x) / 2, (p.y + q.y) / 2}});
        } else if (parts[0] == "track_dangling" || parts[0] == "via_dangling") {
            rules.excluded.push_back({parts[0] == "via_dangling" ? "dangling_via" : "dangling_track", {checkedCoord(std::strtod(parts[1].c_str(), nullptr) - places.minX), checkedCoord(places.maxY - std::strtod(parts[2].c_str(), nullptr))}});
        } else {
            ++left;
        }
    }
    if (left > 0 && report) report->notes.push_back("Findings the KiCad project lists as in order that are reported again here: " + std::to_string(left) + ".");

    const nlohmann::json settings = project.value("net_settings", nlohmann::json::object());
    std::map<std::string, NetClass> others;
    std::string usual;   // the tuning profile of the nets in no class
    for (const nlohmann::json& kicad : settings.value("classes", nlohmann::json::array())) {
        const std::string name = kicad.value("name", std::string());
        NetClass netClass;
        netClass.name = name;
        mm(kicad, "clearance", netClass.clearance);
        mm(kicad, "track_width", netClass.trackWidth);
        mm(kicad, "via_diameter", netClass.viaDiameter);
        mm(kicad, "via_drill", netClass.viaDrill);
        mm(kicad, "diff_pair_width", netClass.pairWidth);
        mm(kicad, "diff_pair_gap", netClass.pairGap);
        if (kicad.contains("tuning_profile") && kicad["tuning_profile"].is_string()) netClass.tuningProfile = kicad["tuning_profile"].get<std::string>();
        if (name == "Default") {
            if (!netClass.tuningProfile.empty()) usual = netClass.tuningProfile;
            if (netClass.clearance > 0) rules.clearance = netClass.clearance;
            if (netClass.trackWidth > 0) rules.trackWidth = netClass.trackWidth;
            if (netClass.viaDiameter > 0) rules.viaDiameter = netClass.viaDiameter;
            if (netClass.viaDrill > 0) rules.viaDrill = netClass.viaDrill;
            rules.pairWidth = netClass.pairWidth, rules.pairGap = netClass.pairGap;
            continue;
        }
        // KiCad 6 lists the nets in the class itself.
        for (const nlohmann::json& net : kicad.value("nets", nlohmann::json::array())) {
            if (net.is_string()) netClass.patterns.push_back(net.get<std::string>());
        }
        others[name] = netClass;
    }
    // KiCad 7 and later: the nets by name or by pattern, kept beside the classes.
    if (settings.contains("netclass_assignments") && settings["netclass_assignments"].is_object()) {
        for (const auto& [net, name] : settings["netclass_assignments"].items()) {
            const std::string className = name.is_string() ? name.get<std::string>() : name.is_array() && !name.empty() && name[0].is_string() ? name[0].get<std::string>() : std::string();
            if (others.count(className)) others[className].patterns.push_back(net);
        }
    }
    for (const nlohmann::json& rule : settings.value("netclass_patterns", nlohmann::json::array())) {
        const std::string className = rule.value("netclass", std::string());
        if (others.count(className) && rule.contains("pattern") && rule["pattern"].is_string()) others[className].patterns.push_back(rule["pattern"].get<std::string>());
    }
    for (auto& [name, netClass] : others) {
        if (netClass.tuningProfile.empty()) netClass.tuningProfile = usual;
        rules.classes.push_back(netClass);   // one without nets too: the schematic may name it
    }
    if (!usual.empty()) {
        NetClass all;
        all.name = "Default", all.patterns = {"*"}, all.tuningProfile = usual;
        rules.classes.push_back(all);
    }
    if (project.contains("tuning_profiles") && project["tuning_profiles"].is_object()) {
        for (const nlohmann::json& entry : project["tuning_profiles"].value("tuning_profiles_impedance_geometric", nlohmann::json::array())) {
            if (!entry.is_object() || !entry.contains("profile_name") || !entry["profile_name"].is_string()) continue;
            const auto number = [](const nlohmann::json& from, const char* key) { return from.is_object() && from.contains(key) && from[key].is_number() ? std::max(0.0, from[key].get<double>()) : 0.0; };
            const auto layer = [&](const nlohmann::json& from, const char* key) { return from.is_object() && from.contains(key) && from[key].is_string() ? board.findLayer(from[key].get<std::string>()) : -1; };
            TuningProfile one;
            one.name = entry["profile_name"].get<std::string>();
            one.pair = number(entry, "type") > 0, one.impedance = number(entry, "target_impedance");
            // The times are in attoseconds.
            one.viaDelay = number(entry, "via_prop_delay") / 1e6, one.bridgeDelay = number(entry, "net_chain_bridge_prop_delay") / 1e6;
            for (const nlohmann::json& there : entry.value("layer_entries", nlohmann::json::array())) {
                if (const int index = layer(there, "signal_layer"); index >= 0) {
                    one.layers.push_back({index, static_cast<Coord>(number(there, "width")), static_cast<Coord>(number(there, "diff_pair_gap")), number(there, "delay") / 1e6});
                }
            }
            for (const nlohmann::json& via : entry.value("via_overrides", nlohmann::json::array())) {
                const int from = layer(via, "signal_layer_from"), to = layer(via, "signal_layer_to");
                if (from >= 0 && to >= 0) one.vias.push_back({from, to, number(via, "delay") / 1e6});
            }
            rules.tuningProfiles.push_back(std::move(one));
        }
    }
    // No clearance on the board under the smallest KiCad allows anywhere.
    rules.clearance = std::max(rules.clearance, smallestClearance);
}

}  // namespace

void importKicadBoard(const std::string& text, Board& board, KicadProjectReport* report) {
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) { readKicadBoard(text, made, told); });
}

Schematic importKicadSchematic(const std::string& path, KicadProjectReport* report) {
    const std::filesystem::path file(path);
    Schematic made = readKicadSchematic(file, (file.parent_path() / file.stem()).string() + ".kicad_pro", report);
    checkSchematic(made);
    return made;
}

bool namesKicadSheets(const std::string& project) { return !topSheets(project).empty(); }

Board importKicadProject(const std::string& path, KicadProjectReport* report) {
    namespace fs = std::filesystem;
    const fs::path given(path);
    // By name, not replace_extension: a project named "stmbl_5.0" has its files as stmbl_5.0.kicad_sch.
    const fs::path base = given.parent_path() / given.stem();
    fs::path schematic = base.string() + ".kicad_sch";
    const fs::path pcb = base.string() + ".kicad_pcb";
    // A project of KiCad 5 or before has its schematic as .sch.
    if (!fs::exists(schematic) && fs::exists(base.string() + ".sch")) schematic = base.string() + ".sch";
    // The project may call its schematic otherwise than itself.
    const std::vector<TopSheet> tops = topSheets(base.string() + ".kicad_pro");
    if (!tops.empty()) schematic = tops.front().file;
    if (!fs::exists(schematic) && !fs::exists(pcb)) {
        throw std::runtime_error("There is no " + schematic.filename().string() + " or " + pcb.filename().string() + " next to " + given.filename().string());
    }
    Board board;
    board.name = given.stem().string();
    if (fs::exists(pcb)) {
        KicadPlaces places;
        std::string text = readFile(pcb);
        fillVariables(text, projectVariables(base.string() + ".kicad_pro"));
        intoBoard(board, report, [&](Board& made, KicadProjectReport* told) { readKicadBoard(text, made, told, &places); });
        places.microVias = text.find("(via micro") != std::string::npos;
        if (fs::exists(base.string() + ".kicad_pro")) {
            readKicadProjectRules(readFile(base.string() + ".kicad_pro"), board, report, places);
        }
        if (fs::exists(base.string() + ".kicad_dru")) {
            std::vector<std::string> left;
            setCustomRules(board.rules, readableRules(readFile(base.string() + ".kicad_dru"), &left));
            if (report) for (const std::string& why : left) report->notes.push_back("A custom rule was left out (it is kept as a remark): " + why);
        }
        if (fs::exists(base.string() + ".kicad_pro") || !board.rules.customRules.empty()) {
            // The copper keeps the clearances of the project, not those it was read with.
            if (board.teardrops) addTeardrops(board);
            fillZones(board);
        }
    } else {
        if (report) report->notes.push_back("The project has no board file; the board is empty.");
        // Its rules and what its checks weigh all the same.
        if (fs::exists(base.string() + ".kicad_pro")) readKicadProjectRules(readFile(base.string() + ".kicad_pro"), board, report, KicadPlaces{});
    }
    if (fs::exists(schematic)) {
        board.schematic = readKicadSchematic(schematic, base.string() + ".kicad_pro", report);
        checkSchematic(board.schematic);
        // Chains of nets the schematic has and the board file does not.
        std::vector<fs::path> top;
        if (board.rules.netChains.empty()) for (const TopSheet& one : tops) top.push_back(one.file);
        if (board.rules.netChains.empty() && top.empty()) top.push_back(schematic);
        for (const fs::path& file : top) {
            const std::string text = readFile(file);
            if (text.find("(net_chain ") == std::string::npos) continue;
            const Node root = Parser(text).parse("schematic");
            for (const Node& one : root.items) {
                if (one.head() != "net_chain" || one.value(0).empty() || !one.child("nets")) continue;
                NetChain chain;
                chain.name = one.value(0);
                const auto end = [&](const char* key) { const Node* there = one.child(key); return there && !there->value(0).empty() ? there->value(0) + "." + there->value(1) : std::string(); };
                chain.from = end("from"), chain.to = end("to");
                if (one.child("net_class")) chain.netClass = one.child("net_class")->value(0);
                for (std::size_t i = 0; i + 1 < one.child("nets")->items.size(); ++i) {
                    const std::string& net = one.child("nets")->value(i);
                    chain.nets.push_back(board.findNet(net) > 0 || net.empty() || net[0] != '/' ? net : net.substr(1));
                }
                if (!chain.nets.empty()) board.rules.netChains.push_back(std::move(chain));
            }
        }
        // What the schematic says beside the circuit. Its nets are called otherwise than those of the board file: found by their pins.
        const Netlist drawn = schematicNetlist(board.schematic);
        for (const NetlistNet& net : drawn.nets) {
            if (net.netClass.empty()) continue;
            std::map<int, int> on;
            for (const auto& [reference, pin] : net.pins) {
                const int index = board.findFootprint(reference);
                if (index < 0) continue;
                for (const Pad& pad : board.footprints[static_cast<std::size_t>(index)].pads) if (pad.name == pin && pad.net > 0) ++on[pad.net];
            }
            const auto most = std::max_element(on.begin(), on.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
            if (most != on.end()) board.nets[static_cast<std::size_t>(most->first)].netClass = net.netClass;
        }
        for (const NetlistComponent& component : drawn.components) {
            const int index = board.findFootprint(component.reference);
            if (index >= 0) board.footprints[static_cast<std::size_t>(index)].partClasses.insert(component.partClasses.begin(), component.partClasses.end());
        }
    } else if (report) {
        report->notes.push_back("The project has no schematic file.");
    }
    // The first set of jobs beside it, the one named as the project before others.
    {
        std::vector<fs::path> sets;
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(base.has_parent_path() ? base.parent_path() : fs::path("."), error)) if (entry.path().extension() == ".kicad_jobset") sets.push_back(entry.path());
        std::sort(sets.begin(), sets.end(), [&](const fs::path& a, const fs::path& b) { return std::pair(a.stem() != base.filename(), a) < std::pair(b.stem() != base.filename(), b); });
        if (!sets.empty()) {
            try {
                std::vector<std::string> notes;
                board.jobs = readJobs(readFile(sets.front().string()), &notes);
                if (sets.size() > 1) notes.push_back("Of " + std::to_string(sets.size()) + " sets of jobs one came over: " + sets.front().filename().string());
                if (report) report->notes.insert(report->notes.end(), notes.begin(), notes.end());
            } catch (const std::exception& failure) {
                if (report) report->notes.push_back(sets.front().filename().string() + ": " + failure.what());
            }
        }
    }
    // The classes of the chains, kept by their names.
    if (!board.rules.netChains.empty() && fs::exists(base.string() + ".kicad_pro")) {
        const nlohmann::json project = nlohmann::json::parse(readFile(base.string() + ".kicad_pro"), nullptr, false);
        if (project.is_object() && project.contains("net_settings") && project["net_settings"].is_object()) {
            for (NetChain& chain : board.rules.netChains) {
                const auto of = [&](const char* key) {
                    const nlohmann::json& settings = project["net_settings"];
                    return settings.contains(key) && settings[key].is_object() && settings[key].contains(chain.name) && settings[key][chain.name].is_string() ? settings[key][chain.name].get<std::string>() : std::string();
                };
                if (const std::string kind = of("net_chain_classes"); !kind.empty()) chain.kind = kind;
                if (const std::string netClass = of("net_chain_netclasses"); !netClass.empty()) chain.netClass = netClass;
            }
        }
    }
    if (board.name.empty()) board.name = given.stem().string();
    return board;
}


}  // namespace ctrleda::io
