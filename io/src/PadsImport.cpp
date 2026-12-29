// PADS Layout, exported as ASCII. The file is made of sections (*PARTDECAL*, *PART*, *ROUTE* ...), each with lines of
// words. In a file marked BASIC every length is in PADS's own unit, 1/38100 of a mil.

#include <array>
#include <cctype>
#include <cstdlib>
#include <map>
#include <optional>
#include <stdexcept>

#include "PadsBinary.h"
#include "TextBoard.h"
#include "ctrleda/io/TextBoards.h"

namespace ctrleda::io {

using namespace core;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Line {
    std::string text;
    std::vector<std::string> words;
};

bool isNumber(const std::string& word) {
    if (word.empty()) return false;
    char* end = nullptr;
    const double value = std::strtod(word.c_str(), &end);
    return end == word.c_str() + word.size() && std::isfinite(value);
}

class Pads {
public:
    Pads(const std::string& text, TextBoard& into) : m_to(into), m_board(into.board) {
        split(text);
        const std::string& head = m_lines.empty() ? std::string() : m_lines[0].text;
        if (head.rfind("!PADS-POWERPCB", 0) != 0) throw std::runtime_error("This is no board and no schematic of PADS, and none P-CAD or gEDA saved as text. P-CAD writes one with File > Save As, kind ASCII");
        m_basic = head.find("BASIC") != std::string::npos;
        if (head.find("METRIC") != std::string::npos || head.find("-MM") != std::string::npos) m_unit = 1e6;
        else if (head.find("INCH") != std::string::npos) m_unit = 25.4e6;
        if (m_basic) m_unit = 1 / 1.5;
        const std::size_t v = head.find("-V");
        m_version = v == std::string::npos ? 9.5 : std::atof(head.c_str() + v + 2);
        if (m_version > 1000) m_version = m_version >= 2007 ? 7 : 6;   // V2005.0, V2007.0 came before V9
        for (const Line& line : m_lines) {
            if (line.text.rfind("*REMARK*", 0) != 0 || line.words.size() < 2 || line.words[1] != "PIECETYPE") continue;
            m_styled = line.text.find("LINESTYLE") != std::string::npos;
            m_styleKnown = true;
            break;
        }
        if (!m_styleKnown) m_styled = m_version > 9.0;
        // What takes no part: remarks and empty lines. Texts of labels may look like anything, but never like these.
        std::vector<Line> kept;
        for (Line& line : m_lines) if (!line.words.empty() && line.words[0] != "*REMARK*") kept.push_back(std::move(line));
        m_lines = std::move(kept);
    }

    void read() {
        // First what the others name: units and layers, the shapes, then what stands on the board.
        sections([&](const std::string& name) {
            if (name == "*PCB*") parameters();
        });
        layers();
        rules();
        sections([&](const std::string& name) {
            if (name == "*VIA*") vias();
            else if (name == "*PARTDECAL*") decals();
            else if (name == "*PARTTYPE*") types();
        });
        sections([&](const std::string& name) {
            if (name == "*PART*") parts();
        });
        sections([&](const std::string& name) {
            if (name == "*NET*" || name == "*ROUTE*") nets(name == "*ROUTE*");
        });
        sections([&](const std::string& name) {
            if (name == "*LINES*" || name == "*BOARD*") lines();
            else if (name == "*POUR*") pours();
            else if (name == "*TEXT*") texts();
        });
        for (Footprint& part : m_board.footprints) {
            for (Pad& pad : part.pads) {
                const auto found = m_pinNet.find(part.reference + "." + pad.name);
                if (found != m_pinNet.end()) pad.net = found->second;
            }
        }
    }

private:
    struct Stack {   // a pad on the side of the part
        std::string shape;
        double size = 0, length = 0, angle = 0, offset = 0, corner = 0;
        double drill = 0, slotAngle = 0, slotLength = 0;
        bool plated = true, opposite = false;
        double mask = -1, paste = -1;
        double back = 0;   // the size on the far side
        // The copper on the inner layers and on the far side, where the file says it apart; the first row says how the layer is meant.
        std::vector<std::pair<int, Stack>> others;
    };
    struct Piece {
        std::string type;
        double width = 0;
        int layer = 0, pin = -1;
        std::string restrictions;
        std::vector<Point> run;       // arcs as short pieces
        Point centre;                 // of a circle
        double radius = 0;
    };
    struct ViaKind {
        double drill = 0, size = 0;
        int from = 0, to = -1;
    };
    enum class What { Copper, Silk, Assembly, Mask, Paste, Other };
    struct LayerIs {
        What what = What::Other;
        bool back = false;
        int copper = 0;
    };

    TextBoard& m_to;
    Board& m_board;
    std::vector<Line> m_lines;
    std::size_t m_at = 0;
    bool m_basic = false, m_styled = true, m_styleKnown = false;
    double m_unit = 25400, m_version = 9.5;
    int m_copper = 0, m_highest = 2;
    std::map<int, LayerIs> m_layers;
    std::map<std::string, Footprint> m_decals;
    std::map<std::string, std::vector<std::string>> m_types;
    std::map<std::string, std::vector<std::string>> m_pinNames;    // of a part type
    std::map<std::string, std::vector<std::string>> m_terminals;   // of a footprint: its pins in their order
    std::map<std::string, ViaKind> m_vias;
    std::map<std::string, int> m_pinNet;

    void split(const std::string& text) {
        std::size_t from = 0;
        while (from < text.size()) {
            std::size_t to = text.find('\n', from);
            if (to == std::string::npos) to = text.size();
            Line line{text.substr(from, to - from), {}};
            while (!line.text.empty() && (line.text.back() == '\r' || line.text.back() == ' ')) line.text.pop_back();
            std::size_t i = 0;
            while (i < line.text.size()) {
                while (i < line.text.size() && std::isspace(static_cast<unsigned char>(line.text[i]))) ++i;
                const std::size_t begin = i;
                while (i < line.text.size() && !std::isspace(static_cast<unsigned char>(line.text[i]))) ++i;
                if (i > begin) line.words.push_back(line.text.substr(begin, i - begin));
            }
            m_lines.push_back(std::move(line));
            from = to + 1;
        }
    }
    static bool isSection(const Line& line) {
        const std::string& word = line.words[0];
        if (word.size() < 3 || word.front() != '*' || word.back() != '*') return false;
        return word != "*SIGNAL*" && word != "*SIG*" && std::all_of(word.begin() + 1, word.end() - 1, [](char c) { return std::isupper(static_cast<unsigned char>(c)); });
    }
    template <typename Act>
    void sections(Act act) {
        for (std::size_t i = 0; i < m_lines.size(); ++i) {
            if (!isSection(m_lines[i])) continue;
            m_at = i + 1;
            act(m_lines[i].words[0]);
        }
    }
    bool more() const { return m_at < m_lines.size() && !isSection(m_lines[m_at]); }
    const Line* next() { return more() ? &m_lines[m_at++] : nullptr; }

    double number(const std::vector<std::string>& words, std::size_t i, double otherwise = 0) const {
        return i < words.size() && isNumber(words[i]) ? std::strtod(words[i].c_str(), nullptr) : otherwise;
    }
    int whole(const std::vector<std::string>& words, std::size_t i, int otherwise = 0) const {
        const double value = number(words, i, otherwise);
        return std::abs(value) < 1e9 ? static_cast<int>(value) : otherwise;
    }
    Coord length(double value) const {
        const double nm = value * m_unit;
        if (!(std::abs(nm) < 1e13)) throw std::runtime_error("The board of PADS cannot be read: the file is damaged");
        return static_cast<Coord>(std::llround(nm));
    }

    void parameters() {
        while (const Line* line = next()) {
            if (line->words[0] == "UNITS" && !m_basic) {
                const int unit = whole(line->words, 1, -1);
                if (unit >= 0 && unit <= 2) m_unit = unit == 0 ? 25400 : unit == 1 ? 1e6 : 25.4e6;
            } else if (line->words[0] == "MAXIMUMLAYER" || line->words[0] == "MAXLAYER") {
                m_copper = std::clamp(whole(line->words, 1), 0, 32);
            }
        }
    }

    // The table of layers in *MISC*: which are copper, and what the others are for.
    void layers() {
        int number = -1;
        std::map<int, std::string> names, kinds;
        for (const Line& line : m_lines) {
            if (line.words[0] == "LAYER" && line.words.size() == 2 && isNumber(line.words[1])) number = whole(line.words, 1);
            else if (number > 0 && line.words[0] == "LAYER_NAME") names[number] = line.text.substr(line.text.find("LAYER_NAME") + 10);
            else if (number > 0 && line.words[0] == "LAYER_TYPE" && line.words.size() > 1) kinds[number] = line.words[1];
            else if (isSection(line)) number = -1;
        }
        int routing = 0;
        for (const auto& [layer, kind] : kinds) if (kind == "ROUTING" && layer == routing + 1) ++routing;
        if (m_copper < 1) m_copper = routing > 0 ? routing : 2;
        m_copper = std::max(m_copper, 2);
        if (routing > 1 && routing < m_copper) m_copper = routing;
        m_board.copperLayers = std::min(m_copper, 32);
        for (int layer = 1; layer <= m_copper; ++layer) m_layers[layer] = {What::Copper, layer == m_copper, layer - 1};
        // As PADS numbers them when the file does not say; files for 250 layers have them a hundred higher.
        const bool many = m_lines[0].text.find("250L") != std::string::npos;
        const std::pair<int, LayerIs> usual[] = {{21, {What::Mask, false}}, {22, {What::Paste, true}}, {23, {What::Paste, false}}, {26, {What::Silk, false}},
                                                 {27, {What::Assembly, false}}, {28, {What::Mask, true}}, {29, {What::Silk, true}}, {30, {What::Assembly, true}}};
        for (const auto& [layer, is] : usual) if (layer > m_copper) m_layers[layer + (many ? 100 : 0)] = is;
        for (const auto& [layer, kind] : kinds) {
            if (layer <= m_copper) continue;
            const What what = kind == "SILK_SCREEN" ? What::Silk : kind == "ASSEMBLY" ? What::Assembly : kind == "SOLDER_MASK" ? What::Mask : kind == "PASTE_MASK" ? What::Paste : What::Other;
            if (what == What::Other) continue;
            std::string name = names[layer];
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            m_layers[layer] = {what, name.find("bot") != std::string::npos || (name.find("top") == std::string::npos && m_layers.count(layer) && m_layers[layer].back), 0};
        }
    }
    // The least of each kind of clearance the file asks anywhere, and the widths.
    void rules() {
        std::map<std::string, double> least;
        const auto kind = [](const std::string& word) -> std::string {
            const std::size_t to = word.find("_TO_");
            if (to == std::string::npos || word.rfind("SAME_NET", 0) == 0) return {};
            if (word == "DRILL_TO_DRILL") return "holes";
            const std::string a = word.substr(0, to), b = word.substr(to + 4);
            const auto copper = [](const std::string& one) { return one == "TRACK" || one == "VIA" || one == "PAD" || one == "SMD" || one == "COPPER"; };
            return copper(a) && copper(b) ? "copper" : a == "OUTLINE" && copper(b) ? "edge" : std::string();
        };
        for (const Line& line : m_lines) {
            if (line.words.size() != 2 || !isNumber(line.words[1])) continue;
            const std::string which = line.words[0] == "MIN_TRACK_WIDTH" ? "least" : line.words[0] == "REC_TRACK_WIDTH" ? "usual" : kind(line.words[0]);
            const double value = number(line.words, 1);
            if (which.empty() || value <= 0) continue;
            const auto [found, fresh] = least.emplace(which, value);
            if (!fresh) found->second = std::min(found->second, value);
        }
        Rules& r = m_board.rules;
        const auto set = [&](Coord& into, const char* which) { if (const auto found = least.find(which); found != least.end() && length(found->second) < fromMm(10)) into = length(found->second); };
        set(r.clearance, "copper"), set(r.edgeClearance, "edge"), set(r.holeToHole, "holes"), set(r.minTrackWidth, "least"), set(r.trackWidth, "usual");
        r.trackWidth = std::max(r.trackWidth, r.minTrackWidth);
        if (least.count("copper")) m_to.note("The clearance of the board is the least the rules of PADS ask between any two kinds of copper.");
    }

    LayerIs layerIs(int layer) const {
        const auto found = m_layers.find(layer);
        return found == m_layers.end() ? LayerIs{} : found->second;
    }

    // "TYPE corners width [style] layer [more]", then the corners; an arc stands in the line of the corner it leaves.
    std::optional<Piece> piece(Point origin) {
        const Line* head = next();
        if (!head) return std::nullopt;
        const std::vector<std::string>& w = head->words;
        Piece made;
        made.type = w[0];
        const int corners = whole(w, 1);
        made.width = number(w, 2);
        const bool styled = m_styled && w.size() > 4 && isNumber(w[4]);
        const std::size_t level = styled ? 4 : 3;
        made.layer = whole(w, level);
        if (made.type.rfind("COP", 0) == 0) made.pin = whole(w, level + 1, -1);
        else if (w.size() > level + 1) made.restrictions = w[level + 1];
        if (made.type == "TAG") return made;
        std::vector<Point> given;
        for (int i = 0; i < corners; ++i) {
            const Line* line = next();
            if (!line) break;
            const std::vector<std::string>& c = line->words;
            const Point at{origin.x + length(number(c, 0)), origin.y + length(number(c, 1))};
            given.push_back(at);
            if (c.size() >= 8) {
                // begin and sweep in tenths of a degree, and the box of the whole circle
                const Point centre{origin.x + length((number(c, 4) + number(c, 6)) / 2), origin.y + length((number(c, 5) + number(c, 7)) / 2)};
                const std::vector<Point> run = TextBoard::arc(at, centre, number(c, 3) / 10);
                made.run.insert(made.run.end(), run.begin(), run.end());
            } else {
                made.run.push_back(at);
            }
        }
        const bool round = made.type == "CIRCLE" || made.type == "COPCIR" || made.type == "KPTCIR" || made.type == "BRDCIR" || made.type == "COPCCO" || made.type == "CIRCUT";
        if (round && given.size() >= 2) {
            made.centre = {(given[0].x + given[1].x) / 2, (given[0].y + given[1].y) / 2};
            made.radius = std::hypot(static_cast<double>(given[0].x - given[1].x), static_cast<double>(given[0].y - given[1].y)) / 2;
            made.run = TextBoard::circle(made.centre, made.radius);
        }
        return made;
    }
    static bool isClosed(const Piece& piece) { return piece.radius > 0 || piece.type.find("CLS") != std::string::npos || piece.type == "CLOSED"; }
    static std::vector<Point> ring(std::vector<Point> run) {
        while (run.size() > 1 && run.front() == run.back()) run.pop_back();
        return run;
    }

    // Drawn lines as graphics of a part or of the board.
    void draw(const Piece& piece, std::vector<FootprintGraphic>& into, DrawLayer layer, bool back) const {
        FootprintGraphic graphic;
        graphic.layer = layer, graphic.back = back;
        graphic.width = std::max<Coord>(length(piece.width), fromMm(0.05));
        if (piece.radius > 0) {
            graphic.kind = FootprintGraphic::Kind::Circle;
            graphic.a = piece.centre, graphic.radius = static_cast<Coord>(std::llround(piece.radius));
            graphic.filled = piece.type.rfind("COP", 0) == 0;
            into.push_back(graphic);
        } else if (piece.type.rfind("COPCLS", 0) == 0) {
            graphic.kind = FootprintGraphic::Kind::Polygon;
            graphic.points = ring(piece.run), graphic.filled = true;
            if (graphic.points.size() >= 3) into.push_back(graphic);
        } else {
            std::vector<Point> run = piece.run;
            if (isClosed(piece) && !run.empty() && run.front() != run.back()) run.push_back(run.front());
            for (std::size_t i = 1; i < run.size(); ++i) {
                if (run[i - 1] == run[i]) continue;
                graphic.a = run[i - 1], graphic.b = run[i];
                into.push_back(graphic);
            }
        }
    }

    // "VISIBLE x y angle layer height width mirrored across up-down", the font, the words.
    FootprintGraphic label(const std::vector<std::string>& w, std::size_t first, std::string words) const {
        FootprintGraphic graphic;
        graphic.kind = FootprintGraphic::Kind::Text;
        graphic.a = {length(number(w, first)), length(number(w, first + 1))};
        graphic.rotation = number(w, first + 2);
        // PADS counts the height of a letter with the room above and below it: the letters themselves are lower.
        graphic.size = std::max<Coord>(length(number(w, first + 4) * 0.7), fromMm(0.1));
        graphic.width = std::max<Coord>(length(number(w, first + 5)), fromMm(0.02));
        graphic.mirrored = first + 6 < w.size() && w[first + 6] == "M";
        const std::string across = first + 7 < w.size() ? w[first + 7] : "LEFT", up = first + 8 < w.size() ? w[first + 8] : "DOWN";
        graphic.align = across == "LEFT" ? -1 : across == "RIGHT" ? 1 : 0;
        graphic.valign = up == "DOWN" ? -1 : up == "UP" ? 1 : 0;
        graphic.text = std::move(words);
        return graphic;
    }
    // The line of a font stands between a label and its words in files newer than version 5.
    void skipFont() {
        if (more() && m_version > 5.9) ++m_at;
    }

    void vias() {
        while (const Line* line = next()) {
            const std::vector<std::string> w = line->words;
            if (w.size() < 3 || !isNumber(w[1]) || !isNumber(w[2])) continue;
            ViaKind kind;
            kind.drill = number(w, 1);
            int low = 0, high = 0;
            for (int i = whole(w, 2); i > 0; --i) {
                const Line* row = next();
                if (!row) break;
                const int layer = whole(row->words, 0);
                const double size = number(row->words, 1);
                const std::string shape = row->words.size() > 2 ? row->words[2] : "R";
                if (layer > m_copper || shape == "RT" || shape == "ST" || shape == "RA" || shape == "SA") continue;
                kind.size = std::max(kind.size, size);
                if (layer > 0 && size > 0) low = low == 0 ? layer : std::min(low, layer), high = std::max(high, layer);
            }
            if (whole(w, 3) > 0 && whole(w, 4) > 0) {
                low = std::min(whole(w, 3), whole(w, 4)), high = std::max(whole(w, 3), whole(w, 4));
                if (low >= 1 && high <= m_copper && !(low == 1 && high == m_copper) && low < high) kind.from = low - 1, kind.to = high - 1;
            }
            m_vias[w[0]] = kind;
        }
    }

    Stack stackOf(const std::vector<std::string>& head, int rows) {
        Stack made;
        std::string first = head.size() > 3 ? head[3] : "";
        made.plated = first != "N";
        if (isNumber(first)) {
            made.drill = number(head, 3);
            made.slotAngle = number(head, 4), made.slotLength = number(head, 5);
        }
        bool have = false, haveFar = false, haveInner = false;
        Stack far, inner;
        for (int i = 0; i < rows; ++i) {
            const Line* line = next();
            if (!line) break;
            const std::vector<std::string>& w = line->words;
            const int layer = whole(w, 0);
            Stack row;
            row.size = number(w, 1);
            row.shape = w.size() > 2 ? w[2] : "R";
            std::size_t at = 3;
            if (row.shape == "OF" || row.shape == "RF" || row.shape == "RC") {
                row.angle = number(w, 3), row.length = number(w, 4), row.offset = number(w, 5);
                at = 6;
                // What follows is a corner, a drill, or both; a lone number of a rectangle is its corner only when a
                // second one comes after it.
                if (row.shape != "OF" && w.size() > 7 && isNumber(w[6]) && isNumber(w[7])) row.corner = number(w, 6), at = 7;
            } else if (row.shape == "S" && w.size() > 4 && isNumber(w[3]) && isNumber(w[4])) {
                row.corner = number(w, 3), at = 4;
            } else if (row.shape == "A") {
                at = 4;
            } else if (row.shape == "RT" || row.shape == "ST") {
                at = 7;
            }
            if (at < w.size() && isNumber(w[at])) {
                if (number(w, at) > 0) made.drill = number(w, at);
                ++at;
            }
            if (at < w.size() && (w[at] == "N" || w[at] == "Y" || w[at] == "P")) made.plated = w[at] != "N", ++at;
            if (at + 1 < w.size() && isNumber(w[at]) && number(w, at + 1) > 0) made.slotAngle = number(w, at), made.slotLength = number(w, at + 1);
            const LayerIs is = layerIs(layer);
            if (layer == -2 || layer == 1) {
                if (!have || row.size > 0) keep(made, row), have = true;
            } else if (layer == -1 || layer == m_copper) {
                keep(far, row), haveFar = true;
            } else if (layer == 0) {
                keep(inner, row), haveInner = true;
            } else if (is.what == What::Mask && !is.back) {
                made.mask = row.size;
            } else if (is.what == What::Paste && !is.back) {
                made.paste = row.size;
            }
        }
        made.back = far.size;
        if (made.size > 0) {
            if (haveInner) made.others.push_back({kInnerForms, inner});
            if (haveFar) made.others.push_back({kFarForm, far});
        }
        if (made.size <= 0 && far.size > 0) keep(made, far), made.opposite = made.drill <= 0;
        else if (made.size <= 0 && inner.size > 0) keep(made, inner);
        return made;
    }
    static void keep(Stack& into, const Stack& row) {
        into.shape = row.shape, into.size = row.size, into.length = row.length, into.angle = row.angle, into.offset = row.offset, into.corner = row.corner;
    }

    Pad padOf(const Stack& stack, Point at, const std::string& name) {
        Pad pad;
        pad.name = name;
        pad.offset = at;
        pad.opposite = stack.opposite;
        pad.width = pad.height = length(stack.size);
        pad.rotation = stack.angle;
        const std::string& shape = stack.shape;
        if (shape == "OF" || shape == "RF" || shape == "RC") {
            pad.width = std::max(length(stack.length), pad.height);
            pad.shape = shape == "OF" ? PadShape::Oval : PadShape::Rect;
            const double angle = stack.angle * kPi / 180, off = static_cast<double>(length(stack.offset));
            pad.offset = {at.x + static_cast<Coord>(std::llround(off * std::cos(angle))), at.y + static_cast<Coord>(std::llround(off * std::sin(angle)))};
            if (shape == "OF" && pad.width == pad.height) pad.shape = PadShape::Circle;
        } else {
            pad.shape = shape == "S" ? PadShape::Rect : PadShape::Circle;
        }
        if (pad.shape == PadShape::Rect && pad.height > 0) {
            const Coord corner = length(std::abs(stack.corner));
            const double ratio = std::min(0.5, static_cast<double>(corner) / static_cast<double>(std::min(pad.width, pad.height)));
            if (stack.corner > 0) pad.shape = PadShape::RoundRect, pad.cornerRatio = ratio;
            else if (shape == "RC" && stack.corner == 0) pad.shape = PadShape::RoundRect, pad.cornerRatio = 0.25;
            else if (stack.corner < 0) {
                const Coord x = pad.width / 2, y = pad.height / 2, c = std::min(corner, std::min(x, y));
                pad.shape = PadShape::Polygon;
                pad.outline = {{-x + c, -y}, {x - c, -y}, {x, -y + c}, {x, y - c}, {x - c, y}, {-x + c, y}, {-x, y - c}, {-x, -y + c}};
            }
        }
        pad.drill = length(stack.drill);
        if (pad.drill > 0) {
            pad.type = PadType::ThroughHole;
            const Coord slot = length(stack.slotLength);
            if (slot > pad.drill) {
                double turned = std::fmod(stack.slotAngle - pad.rotation, 180);
                if (turned < 0) turned += 180;
                if (pad.shape == PadShape::Circle) pad.rotation = stack.slotAngle, turned = 0;
                if (turned < 45 || turned > 135) pad.drillHeight = pad.drill, pad.drill = slot;
                else pad.drillHeight = slot;
            }
            // A hole without plating or without copper round it.
            const Coord widest = std::max(pad.drill, pad.drillHeight);
            if (std::max(pad.width, length(stack.back)) <= widest) {
                pad.type = PadType::Mechanical;
                pad.shape = PadShape::Circle;
                pad.offset = at;
                pad.width = pad.height = widest;
                if (pad.drillHeight > 0) pad.width = pad.drill, pad.height = pad.drillHeight, pad.shape = PadShape::Oval;
                pad.outline.clear();
            } else if (!stack.plated) {
                m_to.note("Pads with a hole that is not plated came over as plated ones.");
            }
            if (pad.type == PadType::ThroughHole) {
                for (const auto& [layer, there] : stack.others) {
                    Stack alone = there;
                    alone.drill = alone.slotLength = 0, alone.others.clear(), alone.mask = alone.paste = -1;
                    Pad other = padOf(alone, at, {});
                    const Coord smallest = pad.drillHeight > 0 ? std::min(pad.drill, pad.drillHeight) : pad.drill;
                    if (std::min(other.width, other.height) <= smallest) {
                        // As wide as the hole: there is no copper. On the inner layers PADS puts a thermal or a pad where it is needed.
                        if (layer == kInnerForms) pad.innerWhereUsed = true;
                        else other.width = other.height = 0, pad.forms[layer] = formOf(other);
                        continue;
                    }
                    const double turnedBy = std::remainder(other.rotation - pad.rotation, 180);
                    if (!(other.offset == pad.offset) || (other.shape != PadShape::Circle && std::abs(turnedBy) > 0.01)) {   // beside the other or turned
                        m_to.note("Pads with another shape on some layers have that of the outer layers everywhere.");
                        continue;
                    }
                    other.rotation = 0;
                    if (!(formOf(other) == formOf(pad))) pad.forms[layer] = formOf(other);
                }
            }
        } else {
            pad.type = PadType::Smd;
        }
        if (stack.mask > 0 && stack.size > 0) pad.maskExpansion = length((stack.mask - stack.size) / 2);
        if (stack.paste == 0) pad.noPaste = true;
        else if (stack.paste > 0 && stack.size > 0) pad.pasteShrink = length((stack.size - stack.paste) / 2);
        return pad;
    }

    void decals() {
        const double unit = m_unit;
        while (const Line* line = next()) {
            const std::vector<std::string> w = line->words;
            if (w.size() < 8 || !isNumber(w[4]) || !isNumber(w[5])) continue;
            // Each footprint says whether it was drawn in millimetres or in mils, whatever the board is in.
            if (!m_basic) m_unit = w[1] == "M" ? 1e6 : w[1] == "I" ? 25400 : unit;
            Footprint part;
            part.name = w[0];
            std::vector<std::pair<int, Piece>> copper;   // of a pin
            for (int i = whole(w, 4); i > 0; --i) {
                const std::optional<Piece> drawn = piece({});
                if (!drawn) break;
                if (drawn->type == "TAG") continue;
                if (drawn->type.rfind("KPT", 0) == 0) {
                    m_to.note("Keepouts inside footprints were left out.");
                } else if (drawn->type.rfind("COP", 0) == 0 && (drawn->layer <= 0 || layerIs(drawn->layer).what == What::Copper)) {
                    if (drawn->type == "COPCUT" || drawn->type == "COPCCO") m_to.note("Cut-outs in the copper of footprints were left out.");
                    else copper.push_back({drawn->pin, *drawn});
                } else {
                    const LayerIs is = layerIs(drawn->layer);
                    // Lines on the side of the part are its outline on the silkscreen; layer 20 is its place.
                    const DrawLayer layer = drawn->layer == 20 && m_copper < 20 ? DrawLayer::Courtyard : is.what == What::Assembly ? DrawLayer::Fabrication
                                            : is.what == What::Mask ? DrawLayer::Mask : is.what == What::Paste ? DrawLayer::Paste
                                            : is.what == What::Other && drawn->layer > 1 ? DrawLayer::Fabrication : DrawLayer::Silkscreen;
                    draw(*drawn, part.graphics, layer, is.back);
                }
            }
            const int labels = whole(w, 7) + whole(w, 8);
            for (int i = 0; i < labels; ++i) {
                const Line* row = next();
                if (!row) break;
                const std::vector<std::string> c = row->words;
                skipFont();
                const Line* words = next();
                if (!words) break;
                if (!isNumber(c[0]) || i >= whole(w, 7)) continue;   // labels are given with the part, where it stands
                FootprintGraphic text = label(c, 0, words->text);
                const LayerIs is = layerIs(whole(c, 3));
                text.layer = is.what == What::Assembly ? DrawLayer::Fabrication : DrawLayer::Silkscreen, text.back = is.back;
                part.graphics.push_back(text);
            }
            std::vector<std::pair<std::string, Point>> pins;
            for (int i = whole(w, 5); i > 0; --i) {
                const Line* row = next();
                if (!row) break;
                std::vector<std::string> c = row->words;
                if (c[0].size() > 1) c[0].erase(0, 1);
                else c.erase(c.begin());
                pins.push_back({c.size() > 4 ? c[4] : std::to_string(pins.size() + 1), {length(number(c, 0)), length(number(c, 1))}});
            }
            std::map<int, Stack> stacks;
            for (int i = whole(w, 6); i > 0; --i) {
                const Line* row = next();
                if (!row) break;
                const std::vector<std::string> head = row->words;
                if (head[0] != "PAD") { --m_at; break; }
                stacks[whole(head, 1)] = stackOf(head, whole(head, 2));
            }
            for (std::size_t i = 0; i < pins.size(); ++i) {
                auto found = stacks.find(static_cast<int>(i) + 1);
                if (found == stacks.end()) found = stacks.find(0);
                if (found == stacks.end()) continue;
                Pad pad = padOf(found->second, pins[i].second, pins[i].first);
                if (pad.width <= 0) {
                    m_to.note("Pins without copper on any layer were left out.");
                    continue;
                }
                part.pads.push_back(pad);
            }
            // Copper drawn in the footprint: a pad of any outline, of the pin it belongs to.
            for (const auto& [pin, drawn] : copper) {
                std::vector<Point> corners = ring(drawn.run);
                if (!isClosed(drawn) || corners.size() < 3) {
                    m_to.note("Lines of copper inside footprints were left out.");
                    continue;
                }
                Point low = corners.front(), high = low;
                for (Point p : corners) low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
                Pad pad;
                pad.name = pin >= 0 && pin < static_cast<int>(pins.size()) ? pins[static_cast<std::size_t>(pin)].first : std::string();
                pad.shape = PadShape::Polygon;
                pad.offset = {(low.x + high.x) / 2, (low.y + high.y) / 2};
                pad.width = high.x - low.x, pad.height = high.y - low.y;
                for (Point p : corners) pad.outline.push_back({p.x - pad.offset.x, p.y - pad.offset.y});
                pad.opposite = drawn.layer > 1 && drawn.layer == m_copper;
                pad.noPaste = true;
                if (drawn.layer <= 1 || drawn.layer == m_copper) part.pads.push_back(pad);
            }
            std::vector<std::string>& order = m_terminals[part.name];
            order.clear();
            for (const auto& pin : pins) order.push_back(pin.first);
            m_decals[part.name] = part;
        }
        m_unit = unit;
    }

    // "NAME DECAL[:OTHER...] ..." and lines that start otherwise.
    void types() {
        while (const Line* line = next()) {
            const std::vector<std::string>& w = line->words;
            if (w.size() < 6 || !isNumber(w[3]) || !isNumber(w[4])) continue;
            std::vector<std::string> names;
            std::size_t from = 0;
            for (std::size_t colon; (colon = w[1].find(':', from)) != std::string::npos; from = colon + 1) names.push_back(w[1].substr(from, colon - from));
            names.push_back(w[1].substr(from));
            m_types[w[0]] = names;
            // "NAME DECAL KIND GATES SIGNALS NAMES ...": the pins of the gates, those of fixed nets, then the names.
            const std::string type = w[0];
            const int gates = whole(w, 3), signals = whole(w, 4), named = whole(w, 5);
            if (named <= 0) continue;
            for (int gate = 0; gate < gates && more() && m_lines[m_at].words[0] == "G"; ++gate) {
                int left = whole(next()->words, 2);
                while (left > 0 && more()) left -= static_cast<int>(next()->words.size());
            }
            for (int i = 0; i < signals && more(); ++i) ++m_at;
            std::vector<std::string>& list = m_pinNames[type];
            while (static_cast<int>(list.size()) < named && more()) for (const std::string& name : next()->words) list.push_back(name);
        }
    }

    void parts() {
        int lost = 0;
        while (const Line* line = next()) {
            const std::vector<std::string> w = line->words;
            if (w.size() < 5 || !isNumber(w[2]) || !isNumber(w[3]) || !isNumber(w[4])) continue;
            Footprint part;
            const std::size_t at = w[1].find('@');
            const std::string type = w[1].substr(0, at);
            std::string decal = at == std::string::npos ? "" : w[1].substr(at + 1);
            const int other = whole(w, 7, -1);
            if (decal.empty()) {
                const auto found = m_types.find(type);
                decal = found == m_types.end() ? type : found->second[other > 0 && other < static_cast<int>(found->second.size()) ? static_cast<std::size_t>(other) : 0];
            }
            const auto shape = m_decals.find(decal.substr(0, decal.find(':')));
            if (shape != m_decals.end()) part = shape->second;
            else ++lost, part.name = decal;
            part.reference = w[0];
            part.value = type;
            part.position = {length(number(w, 2)), length(number(w, 3))};
            // PADS turns a part and then puts it on the other side; here it is turned there, so the other way round.
            const double turned = std::fmod(number(w, 4), 360);
            part.locked = w.size() > 5 && w[5] == "G";
            const bool back = w.size() > 6 && w[6] == "M";
            part.side = back ? Side::Back : Side::Front;
            part.rotation = back ? std::fmod(360 - turned, 360) : turned;
            // Pins with names of their own ("A", "K"), in the order of the pins of the footprint.
            if (const auto names = m_pinNames.find(type), pins = m_terminals.find(shape == m_decals.end() ? std::string() : shape->first); names != m_pinNames.end() && pins != m_terminals.end()) {
                std::map<std::string, std::string> called;
                for (std::size_t i = 0; i < names->second.size() && i < pins->second.size(); ++i) called[pins->second[i]] = names->second[i];
                for (Pad& pad : part.pads) if (const auto name = called.find(pad.name); name != called.end()) pad.name = name->second;
            }
            int labels = w.size() > 6 ? whole(w, w.size() - 1) : 0;
            if (more() && m_lines[m_at].words[0] == ".REUSE.") ++m_at;
            std::vector<FootprintGraphic> made;
            for (; labels > 0; --labels) {
                const Line* row = next();
                if (!row) break;
                const std::vector<std::string> c = row->words;
                skipFont();
                const Line* words = next();
                if (!words) break;
                const bool name = words->text == "Ref.Des.", value = words->text == "Part Type";
                if ((!name && !value) || c[0] == "NONE" || c.size() < 7) continue;
                FootprintGraphic text = label(c, 1, name ? "${REFERENCE}" : "${VALUE}");
                const LayerIs is = layerIs(whole(c, 4));
                text.layer = value || is.what == What::Assembly ? DrawLayer::Fabrication : DrawLayer::Silkscreen;
                text.mirrored = false;
                made.push_back(text);
            }
            if (made.empty()) {
                FootprintGraphic text;
                text.kind = FootprintGraphic::Kind::Text, text.text = "${REFERENCE}", text.layer = DrawLayer::Fabrication, text.size = fromMm(1), text.width = fromMm(0.15);
                made.push_back(text);
            }
            part.graphics.insert(part.graphics.end(), made.begin(), made.end());
            // "R{1-20}": a row of parts alike.
            const std::size_t open = part.reference.find('{'), dash = part.reference.find('-', open), close = part.reference.find('}', dash);
            if (open != std::string::npos && dash != std::string::npos && close != std::string::npos) {
                const std::string stem = part.reference.substr(0, open);
                const int first = std::atoi(part.reference.c_str() + open + 1), last = std::atoi(part.reference.c_str() + dash + 1);
                for (int i = first; i <= last && i < first + 5000; ++i) part.reference = stem + std::to_string(i), m_board.footprints.push_back(part);
            } else {
                m_board.footprints.push_back(part);
            }
        }
        if (lost) m_to.note("Parts whose footprint is not in the file stand on the board without pads.");
    }

    void nets(bool routed) {
        int net = 0;
        struct At { Point p; int layer; double width; };
        std::optional<At> before;
        std::optional<std::pair<Point, bool>> centre;   // of an arc, and whether it goes round to the left
        std::set<std::tuple<int, Coord, Coord>> placed;
        const auto via = [&](Point p, const ViaKind& kind) {
            if (kind.size <= 0 || kind.drill <= 0 || !placed.insert({net, p.x, p.y}).second) return;
            Via made;
            made.net = net, made.position = p, made.diameter = length(kind.size), made.drill = length(kind.drill), made.from = kind.from, made.to = kind.to;
            m_board.vias.push_back(made);
        };
        while (const Line* line = next()) {
            const std::vector<std::string>& w = line->words;
            if (w[0] == "*SIGNAL*" || w[0] == "*SIG*") {
                std::string name = w.size() > 1 ? w[1] : "";
                const int known = m_board.findNet(name);
                net = known > 0 ? known : m_board.addNet(name);
                before.reset(), centre.reset();
                continue;
            }
            // Pins, "U1.3 R2.1", also of parts that are called by a number; a corner of a route has four numbers at least.
            if (!routed || w.size() < 4 || !std::all_of(w.begin(), w.begin() + 4, isNumber)) {
                before.reset(), centre.reset();
                for (const std::string& word : w) {
                    const std::size_t dot = word.rfind('.');
                    if (dot != std::string::npos && dot > 0 && dot + 1 < word.size() && word[0] != '.') m_pinNet.emplace(word, net);
                }
                continue;
            }
            if (net <= 0) continue;
            const At here{{length(number(w, 0)), length(number(w, 1))}, whole(w, 2), number(w, 3)};
            const ViaKind* kind = nullptr;
            bool turn = false, left = false;
            for (std::size_t i = 5; i < w.size(); ++i) {
                if (w[i] == "CW" || w[i] == "CCW") turn = true, left = w[i] == "CCW";
                else if (const auto found = m_vias.find(w[i]); found != m_vias.end()) kind = &found->second;
            }
            if (turn) {
                centre = std::pair{here.p, left};
                continue;
            }
            // A line says where a piece begins, and on which layer and how wide it goes on; layer 0 is not laid, 65 is the end.
            if (before && before->layer >= 1 && before->layer <= m_copper) {
                std::vector<Point> run{before->p, here.p};
                if (centre) {
                    const auto angle = [&](Point p) { return std::atan2(static_cast<double>(p.y - centre->first.y), static_cast<double>(p.x - centre->first.x)) * 180 / kPi; };
                    double sweep = angle(here.p) - angle(before->p);
                    if (centre->second) while (sweep <= 0) sweep += 360;
                    else while (sweep >= 0) sweep -= 360;
                    run = TextBoard::arc(before->p, centre->first, sweep, &here.p);
                }
                m_to.track(net, before->layer - 1, run, length(before->width));
            }
            centre.reset();
            if (kind) via(here.p, *kind);
            before = here;
        }
    }

    void addKeepout(const Piece& drawn) {
        Keepout keepout;
        keepout.outline = ring(drawn.run);
        if (keepout.outline.size() < 3) return;
        keepout.layer = drawn.layer >= 1 && drawn.layer <= m_copper ? drawn.layer - 1 : -1;
        const std::string& r = drawn.restrictions;
        const auto has = [&](char c) { return r.find(c) != std::string::npos; };
        if (!r.empty() && !isNumber(r)) {
            keepout.tracks = has('R'), keepout.vias = has('V');
            keepout.copper = has('R') || has('V') || has('C');
            keepout.parts = has('P');
            if (!keepout.copper && !keepout.parts) return;
        }
        m_board.keepouts.push_back(keepout);
    }

    void lines() {
        while (const Line* line = next()) {
            const std::vector<std::string> w = line->words;
            if (w.size() < 5 || !isNumber(w[2]) || !isNumber(w[3]) || !isNumber(w[4])) continue;
            const std::string& type = w[1];
            const Point origin{length(number(w, 2)), length(number(w, 3))};
            const int texts = whole(w, 6);   // after the pieces come flags, then how many texts and the net
            std::string signal;
            for (std::size_t i = 6; i < w.size(); ++i) if (!isNumber(w[i])) signal = w[i];
            const int net = signal.empty() ? 0 : std::max(0, m_board.findNet(signal));
            if (more() && m_lines[m_at].words[0] == ".REUSE.") ++m_at;
            for (int i = whole(w, 4); i > 0; --i) {
                const std::optional<Piece> drawn = piece(origin);
                if (!drawn) break;
                if (drawn->type == "TAG" || drawn->run.empty()) continue;
                const LayerIs is = layerIs(drawn->layer);
                if (type == "BOARD" || drawn->type.rfind("BRD", 0) == 0) {
                    if (isClosed(*drawn)) m_to.closed.push_back(ring(drawn->run));
                    else m_to.edge(drawn->run);
                } else if (type == "KEEPOUT" || type == "PLACEMENT_KEEPOUT" || type == "RESTRICTAREA" || drawn->type.rfind("KPT", 0) == 0) {
                    Piece area = *drawn;
                    if (type == "PLACEMENT_KEEPOUT") area.restrictions = "P";
                    addKeepout(area);
                } else if (is.what == What::Copper && (drawn->type == "COPCUT" || drawn->type == "COPCCO" || type == "COPCUT")) {
                    m_to.note("Cut-outs in drawn copper were left out.");
                } else if (is.what == What::Copper && drawn->type.rfind("COP", 0) == 0 && isClosed(*drawn)) {
                    Zone zone;
                    zone.net = net, zone.layer = is.copper, zone.solid = true, zone.keepIslands = true;
                    zone.outline = ring(drawn->run);
                    zone.minWidth = std::max<Coord>(std::min<Coord>(length(drawn->width), fromMm(0.25)), fromMm(0.05));
                    if (zone.outline.size() >= 3) m_board.zones.push_back(zone);
                } else if (is.what == What::Copper) {
                    std::vector<Point> run = drawn->run;
                    if (isClosed(*drawn)) run.push_back(run.front());
                    m_to.track(net, is.copper, run, length(drawn->width));
                } else {
                    draw(*drawn, m_board.drawings, is.what == What::Silk ? DrawLayer::Silkscreen : is.what == What::Assembly ? DrawLayer::Fabrication
                                                   : is.what == What::Mask ? DrawLayer::Mask : is.what == What::Paste ? DrawLayer::Paste : DrawLayer::Drawings, is.back);
                }
            }
            for (int i = 0; i < texts; ++i) if (!text(origin)) break;
        }
    }

    // A text of the board: "x y angle layer height width mirrored across up-down", the font, the words.
    bool text(Point origin) {
        if (!more() || m_lines[m_at].words.size() < 7 || !isNumber(m_lines[m_at].words[0])) return false;
        const std::vector<std::string> w = next()->words;
        skipFont();
        const Line* words = next();
        if (!words) return false;
        FootprintGraphic graphic = label(w, 0, words->text);
        graphic.a = {graphic.a.x + origin.x, graphic.a.y + origin.y};
        const LayerIs is = layerIs(whole(w, 3));
        if (is.what == What::Copper) m_to.note("Texts in copper came over on the silkscreen of their side.");
        graphic.layer = is.what == What::Assembly ? DrawLayer::Fabrication : is.what == What::Mask ? DrawLayer::Mask : is.what == What::Other ? DrawLayer::Drawings : DrawLayer::Silkscreen;
        graphic.back = is.back;
        // Mirrored is how a text on the back is read: there it is written so by itself.
        graphic.mirrored = graphic.mirrored != graphic.back;
        m_board.drawings.push_back(graphic);
        return true;
    }
    void texts() {
        while (more()) if (!text({})) ++m_at;
    }

    void pours() {
        struct Area { Zone zone; int order; };
        std::vector<Area> areas;
        while (const Line* line = next()) {
            const std::vector<std::string> w = line->words;
            if (w.size() < 6 || !isNumber(w[2]) || !isNumber(w[3]) || !isNumber(w[4])) continue;
            const Point origin{length(number(w, 2)), length(number(w, 3))};
            for (int i = whole(w, 4); i > 0; --i) {
                const Line* head = next();
                if (!head) break;
                const std::vector<std::string> h = head->words;
                const int rows = whole(h, 1) + whole(h, 2), layer = whole(h, 4);
                std::vector<Point> run;
                std::optional<std::pair<Point, double>> arc;
                for (int k = 0; k < rows; ++k) {
                    const Line* row = next();
                    if (!row) break;
                    const Point p{origin.x + length(number(row->words, 0)), origin.y + length(number(row->words, 1))};
                    if (row->words.size() >= 4) {   // the centre of an arc: from the corner before to the one after
                        arc = std::pair{p, number(row->words, 3) / 10};
                    } else if (arc && !run.empty()) {
                        const std::vector<Point> bent = TextBoard::arc(run.back(), arc->first, arc->second, &p);
                        run.insert(run.end(), bent.begin() + 1, bent.end());
                        arc.reset();
                    } else {
                        run.push_back(p);
                    }
                }
                // Only what was drawn: how it was filled, with its spokes, is worked out here anew.
                if (w[1] != "POUROUT") continue;
                if ((h[0] == "CIRCLE" || h[0] == "CIRCUT") && run.size() >= 2) {
                    const Point c{(run[0].x + run[1].x) / 2, (run[0].y + run[1].y) / 2};
                    run = TextBoard::circle(c, std::hypot(static_cast<double>(run[0].x - run[1].x), static_cast<double>(run[0].y - run[1].y)) / 2);
                }
                run = ring(run);
                if (run.size() < 3 || layer < 1 || layer > m_copper) continue;
                if (h[0] == "POCUT" || h[0] == "CUTOUT" || h[0] == "CIRCUT") {
                    Keepout hole;
                    hole.outline = run, hole.layer = layer - 1, hole.tracks = false, hole.vias = false;
                    m_board.keepouts.push_back(hole);
                    continue;
                }
                Zone zone;
                zone.net = w.size() > 7 ? std::max(0, m_board.findNet(w[7])) : 0;
                zone.layer = layer - 1, zone.outline = run;
                zone.minWidth = std::clamp<Coord>(length(number(h, 3)), fromMm(0.1), fromMm(0.3));
                zone.padConnection = Zone::PadConnection::Thermal;
                areas.push_back({zone, whole(w, 10)});
            }
        }
        int last = 0;
        for (const Area& area : areas) last = std::max(last, area.order);
        for (Area& area : areas) area.zone.priority = last - area.order, m_board.zones.push_back(area.zone);   // PADS pours the lowest first
    }
};

}  // namespace

void importPadsBoard(const std::string& text, Board& board, KicadProjectReport* report) {
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        TextBoard into(made, told);
        const std::string words = isPadsBinaryBoard(text) ? padsBoardAsText(text, [&](const std::string& note) { into.note(note); }) : std::string();
        Pads pads(asUtf8(words.empty() ? text : words), into);
        pads.read();
        into.adopt();
        into.finish();
    });
}

}  // namespace ctrleda::io
