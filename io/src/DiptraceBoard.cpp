// Boards of DipTrace: the records in the order they stand in the file, and the board made from them.
#include "ctrleda/io/Diptrace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include "DiptraceFile.h"
#include "TextBoard.h"

namespace ctrleda::io {

using namespace core;
using namespace diptrace;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kUsual = -10000;   // a width that is not told
constexpr double kNorm = 10000;  // drawings of a part are in ten thousandths of its size

struct PadIs {
    int index = 0, net = -1, width = 0, height = 0, drill = 0, drillHeight = 0, shape = 0;
    Place at;
    std::string number, label;
    bool turned = false, slot = false, smd = false;
    std::vector<Place> corners;
};
struct Hole {
    Place at;
    int outer = 0, drill = 0;
};
struct Part {
    int quarters = 0, index = 0, width = 0, height = 0;
    bool back = false;
    std::optional<double> angle;
    Place at;
    std::string library, pattern, name, reference, value;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<PadIs> pads;
    std::vector<Drawn> drawn;
    std::vector<Hole> holes;
};
struct Node {
    Place at;
    int layer = 0, width = 0, viaDiameter = 0, viaDrill = 0, viaKind = -1;
};
struct NetIs {
    int index = 0;
    std::string name;
    std::vector<std::vector<Node>> chains;
};
struct Words {   // a text or a drawing of the board
    int quarters = 0, layer = 0, kind = 0, size = 0, width = 0;
    Place from, to;
    std::string text;
};
struct Pour {
    int layer = 0, net = -1, width = 0, clearance = 0, spokes = 0, spokeWidth = 0;
    bool noIslands = true;
    std::vector<Place> corners;
};
struct ClassIs {
    std::string name;
    int width = 0, clearance = 0;
    std::vector<int> nets;
};
struct ViaKind {
    int from = 0, to = -1;
};
struct Layer {
    std::string name;
    bool plane = false;
    int net = -1;
};

struct File {
    explicit File(const std::string& bytes) : in(bytes, "DTBOARD", 38) {}

    Reader in;
    std::vector<std::pair<Place, bool>> outline;   // true: the middle of an arc
    std::vector<Layer> layers;
    std::vector<ViaKind> viaKinds;
    std::vector<ClassIs> classes;
    std::vector<Part> parts;
    std::vector<NetIs> nets;
    std::vector<Words> words;
    std::vector<Pour> pours;
    bool whole = false;   // read to the end of the pours

    void read() {
        in.skip("Lii");
        if (in.version > 37) in.skip("s"); else in.skip("i");
        in.skip("bLLLL");
        for (int i = in.count(9); i > 0; --i) {
            const Place at = in.place();
            outline.push_back({at, in.byte() != 0});
        }
        in.skip("biiLLbLLLLbbb");
        for (int i = in.count(20); i > 0; --i) {
            Layer layer;
            in.skip("bibbb");
            layer.name = in.text(), layer.plane = in.whole() == 1;
            in.skip("i");
            layer.net = in.whole();
            in.skip("Lb");
            layers.push_back(layer);
        }
        in.skip("iiiiiisLLbLLbbbbbssb");
        kinds();
        for (int i = in.count(30); i > 0; --i) netClass();
        in.skip("bi");
        for (int i = in.count(100); i > 0; --i) parts.push_back(part());
        for (int i = in.count(30); i > 0; --i) in.skip("bLLLLiiiib");   // what is not routed yet
        for (int i = in.count(40); i > 0; --i) nets.push_back(net());
        for (int i = in.count(50); i > 0; --i) words.push_back(text());
        for (int i = in.count(14); i > 0; --i) in.skip("bbbiLL");
        in.skip("LLLLLL");
        for (int i = 0; i < 6; ++i) skipTitle(in);
        in.skip("biiisibLLLi");
        for (int i = in.count(40); i > 0; --i) pours.push_back(pour());
        whole = true;
        angles();
    }

private:
    void kinds() {
        const int groups = in.old ? 0 : in.count(10);
        int vias = 0;
        if (groups > 0) {
            for (int i = 0; i < groups; ++i) in.skip("sbbbiii"), vias += in.count();
        } else {
            if (!in.old) for (int i = in.count(8); i > 0; --i) {
                in.skip("si");
                for (int k = in.count(5); k > 0; --k) in.skip("is");
            }
            vias = in.count(15);
        }
        for (int i = 0; i < vias; ++i) {
            in.skip("sbLL");
            ViaKind kind;
            kind.from = in.whole(), kind.to = in.whole();
            viaKinds.push_back(kind);
        }
    }
    void netClass() {
        ClassIs made;
        made.name = in.text();
        in.skip("ibbbb");
        for (int i = 0, n = in.count(100); i < n; ++i) {
            std::array<int, 25> values;
            for (int& one : values) one = in.length();
            if (i == 0) made.width = values[0], made.clearance = values[3];
        }
        in.skip("LL");
        for (int i = in.count(3); i > 0; --i) made.nets.push_back(in.whole());
        in.skip("bbbbiiLLLii");
        classes.push_back(made);
    }
    PadIs pad() {
        PadIs made;
        made.turned = in.byte() != 0;
        made.index = in.whole(), made.net = in.whole(), made.at = in.place();
        made.number = in.text(), made.label = in.text();
        made.width = in.length(), made.height = in.length(), made.drill = in.length(), made.drillHeight = in.length();
        made.slot = in.whole() == 1, made.smd = in.byte() != 0, made.shape = in.whole();
        in.skip("b");
        made.corners = in.places();
        in.skip("bii");
        for (int i = in.count(13); i > 0; --i) in.skip("iiiL");
        in.skip("bbbbbLLb");
        return made;
    }
    Part part() {
        Part made;
        in.skip("bbiii");
        made.quarters = in.whole();
        in.skip("i");
        made.index = in.whole();
        in.skip("ibiiiiLLLL");
        const int side = in.byte();
        in.skip("i");
        made.back = in.byte() != 0 && side != 0;
        in.skip("iLLbb");
        for (int i = in.count(7); i > 0; --i) {
            const std::string name = in.text(), value = in.text();
            in.skip("i");
            made.fields.push_back({name, value});
        }
        in.skip("iiLb");
        made.library = in.text();
        in.skip("i");
        in.places();
        in.skip("bbbb");
        made.at = in.place();
        in.skip("LLbLbbii");
        made.pattern = in.text();
        made.width = in.length(), made.height = in.length();
        in.skip("LLLLii");
        made.name = in.text(), made.reference = in.text(), made.value = in.text();
        in.skip("s");
        const int pads = in.count(60);
        for (int i = 0; i < pads; ++i) {
            PadIs one = pad();
            if (i > 0 && i + 1 < pads) made.pads.push_back(std::move(one));   // the first and the last stand for none
        }
        for (int i = in.count(50); i > 0; --i) made.drawn.push_back(readDrawn(in));
        const int holes = in.count(18);
        for (int i = 0; i < holes; ++i) {
            Hole one;
            in.skip("b");
            one.at = in.place(), one.outer = in.length(), one.drill = in.length();
            in.skip("b");
            if (i > 0 && i + 1 < holes) made.holes.push_back(one);
        }
        for (int i = in.count(60); i > 0; --i) in.skip(kDimension);
        in.skip(kModel);
        return made;
    }
    NetIs net() {
        NetIs made;
        in.skip("bbiii");
        made.index = in.whole();
        in.skip("iLL");
        made.name = in.text();
        in.skip("LLbbbbbbbbi");
        for (int i = in.count(6); i > 0; --i) in.skip("ii");
        for (int i = in.count(30); i > 0; --i) {
            in.skip("iiiiiibbbbbii");
            std::vector<Node> chain;
            for (int k = in.count(41); k > 0; --k) {
                Node node;
                node.at = in.place(), node.layer = in.whole();
                in.skip("i");
                node.width = in.length(), node.viaDiameter = in.length();
                in.skip("bib");
                node.viaKind = in.whole(), node.viaDrill = in.length();
                in.skip("iib");
                chain.push_back(node);
            }
            made.chains.push_back(std::move(chain));
        }
        return made;
    }
    Words text() {
        Words made;
        in.skip("bb");
        made.quarters = in.whole();
        in.skip("b");
        made.layer = in.whole();
        in.skip("i");
        made.kind = in.whole(), made.size = in.whole();
        in.skip("iibbbbbbbbb");
        made.width = in.length();
        in.skip("i");
        made.from = in.place(), made.to = in.place(), made.text = in.text();
        in.skip("sbibLLib");
        return made;
    }
    Pour pour() {
        Pour made;
        in.skip("bbbL");
        made.clearance = in.length();
        in.skip("Li");
        made.layer = in.whole(), made.net = in.whole(), made.corners = in.places();
        for (int i = in.count(19); i > 0; --i) in.skip("LLLLi");   // the lines it is filled with
        for (int i = in.count(6); i > 0; --i) {
            // Now and then there is an outline less than the count says; none has no corner.
            const std::size_t here = in.at();
            if (in.count(8) == 0) {
                in.to(here);
                break;
            }
            in.to(here);
            in.places(), in.skip("i");
        }
        in.skip("i");
        made.spokes = in.whole(), made.width = in.length(), made.spokeWidth = in.length();
        for (int i = in.count(23); i > 0; --i) in.skip("LLLLLi");
        in.skip("bbbbL");
        const int region = in.byte(), internal = in.byte(), alone = in.byte();
        made.noIslands = region != 0 || internal != 0 || alone != 0;
        in.skip("ibbiLbbi");
        return made;
    }
    // A part is turned by quarters, and since version 47 by any angle: that stands far behind, in a list with the size of
    // each part. It is taken when the whole list is found and says of every part the quarter it has.
    void angles() {
        const std::string& bytes = in.bytes();
        const auto written = [](int value) {
            const std::uint32_t raw = static_cast<std::uint32_t>(value + 1'000'000'000);
            return std::string{static_cast<char>(raw >> 24), static_cast<char>(raw >> 16), static_cast<char>(raw >> 8), static_cast<char>(raw)};
        };
        std::size_t from = in.at();
        std::vector<double> found;
        for (const Part& one : parts) {
            std::size_t best = std::string::npos;
            double angle = 0;
            for (const std::string& size : {written(one.width) + written(one.height), written(one.height) + written(one.width)}) {
                for (std::size_t at = bytes.find(size, from); at != std::string::npos && at < best && at + 16 <= bytes.size(); at = bytes.find(size, at + 1)) {
                    const auto digit = [&](std::size_t i) { return static_cast<std::int64_t>(static_cast<unsigned char>(bytes[at + i])); };
                    const std::int64_t value = ((digit(8) << 24) | (digit(9) << 16) | (digit(10) << 8) | digit(11)) - 1'000'000'000;
                    if (std::abs(value) > 700'000 || digit(12) > 1 || digit(13) > 1 || digit(14) != 0x0F || digit(15) != 0x42) continue;
                    best = at, angle = static_cast<double>(value) / 1e4 * 180 / kPi;
                    break;
                }
            }
            const double off = angle - 90 * one.quarters, turns = std::round(off / 360);
            if (best == std::string::npos || std::abs(off - 360 * turns) > 45.1) return;
            from = best + 12;
            found.push_back(angle);
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const double near = std::round(found[i] / 90) * 90;
            parts[i].angle = std::abs(found[i] - near) < 0.05 ? near : std::round(found[i] * 100) / 100;
        }
    }
};

class Maker {
public:
    Maker(File& file, TextBoard& to) : m_file(file), m_to(to), m_board(to.board) {}

    void make() {
        m_board.copperLayers = std::clamp(static_cast<int>(m_file.layers.size()), 2, 32);
        nets();
        outline();
        for (const Part& one : m_file.parts) part(one);
        copper();
        pours();
        for (const Words& one : m_file.words) words(one);
        rules();
        if (!m_file.whole) m_to.note("A part of the file could not be read and was left out.");
    }

private:
    File& m_file;
    TextBoard& m_to;
    Board& m_board;
    std::map<int, int> m_nets;

    static Point point(Place at) { return {toCoord(at.x), toCoord(-static_cast<double>(at.y))}; }
    int netOf(int index) const {
        const auto found = m_nets.find(index);
        return found == m_nets.end() ? 0 : found->second;
    }

    void nets() {
        std::vector<std::pair<int, std::string>> all;
        for (const NetIs& one : m_file.nets) all.push_back({one.index, asUtf8(one.name)});
        for (const auto& [index, name] : netNames(all)) m_nets[index] = m_board.addNet(name);
    }

    static std::vector<Point> through(Point a, Point middle, Point b) {
        std::vector<Point> run = arcPoints(a, b, arcBow(a, b, middle));
        if (run.empty()) run = {a, b};
        run.front() = a, run.back() = b;
        return run;
    }
    void outline() {
        const auto& corners = m_file.outline;
        std::vector<Point> ring;
        const std::size_t n = corners.size();
        for (std::size_t i = 0; i < n; ++i) {
            const auto& [at, middle] = corners[i];
            if (!middle || n < 3 || corners[(i + n - 1) % n].second || corners[(i + 1) % n].second) {
                ring.push_back(point(at));
                continue;
            }
            const std::vector<Point> run = through(point(corners[(i + n - 1) % n].first), point(at), point(corners[(i + 1) % n].first));
            if (run.size() > 2) ring.insert(ring.end(), run.begin() + 1, run.end() - 1);
        }
        while (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
        if (ring.size() >= 3) m_to.closed.push_back(std::move(ring));
    }

    // Letters: `size` in points is the height of the whole line, capitals reach seven tenths of it.
    static Coord heightOf(int size) { return static_cast<Coord>(std::clamp(size, 1, 500) * 352'778 * 0.716); }

    bool shaped(const PadIs& from, Pad& pad) const {
        pad.width = toCoord(from.width), pad.height = toCoord(from.height);
        if (from.shape == 3 && from.corners.size() >= 3) {
            pad.shape = PadShape::Polygon;
            Point low = point(from.corners[0]), high = low;
            for (const Place& corner : from.corners) {
                const Point p = point(corner);
                pad.outline.push_back(p);
                low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
            }
            // Its box is to lie round the middle.
            const Point middle{(low.x + high.x) / 2, (low.y + high.y) / 2};
            for (Point& p : pad.outline) p = {p.x - middle.x, p.y - middle.y};
            const Point way = from.turned ? Point{-middle.y, middle.x} : middle;
            pad.offset = {pad.offset.x + way.x, pad.offset.y + way.y};
            pad.width = high.x - low.x, pad.height = high.y - low.y;
        } else if (from.shape == 2) {
            pad.shape = PadShape::Rect;
        } else {
            pad.shape = pad.width == pad.height ? PadShape::Circle : PadShape::Oval;
        }
        return pad.width > 0 && pad.height > 0;
    }

    void part(const Part& from) {
        if (from.pattern.empty() && from.library.empty() && (from.name == "Static Via" || from.name == "Via") && !from.pads.empty()) {
            const PadIs& pad = from.pads.front();
            Via via;
            via.net = netOf(pad.net), via.position = point({from.at.x + pad.at.x, from.at.y + pad.at.y});
            via.diameter = toCoord(pad.width), via.drill = toCoord(pad.drill);
            if (via.diameter > 0 && via.drill > 0 && via.drill < via.diameter) m_board.vias.push_back(via);
            return;
        }
        Footprint made;
        made.reference = asUtf8(from.reference), made.value = asUtf8(from.value.empty() ? from.name : from.value);
        made.name = asUtf8(from.pattern.empty() ? from.name : from.pattern);
        made.position = point(from.at), made.side = from.back ? Side::Back : Side::Front;
        // The other side is reached by turning a part over its horizontal axis, here over the vertical one.
        made.rotation = std::fmod(from.angle.value_or(90.0 * from.quarters) + (from.back ? 180 : 0), 360);
        if (made.rotation < 0) made.rotation += 360;
        for (const auto& [name, value] : from.fields) if (!name.empty() && !value.empty()) made.fields[asUtf8(name)] = asUtf8(value);
        for (const PadIs& one : from.pads) {
            Pad pad;
            pad.name = asUtf8(one.number), pad.offset = point(one.at), pad.net = netOf(one.net);
            pad.rotation = one.turned ? 90 : 0;
            if (!shaped(one, pad)) continue;
            if (!one.smd && one.drill > 0) {
                pad.type = PadType::ThroughHole, pad.drill = toCoord(one.drill);
                if (one.slot && one.drillHeight > 0 && one.drillHeight != one.drill) pad.drillHeight = toCoord(one.drillHeight);
                if (pad.drill >= pad.width && std::max(pad.drill, pad.drillHeight) >= pad.height) pad.type = PadType::Mechanical, pad.net = 0;
            }
            made.pads.push_back(std::move(pad));
        }
        for (const Hole& one : from.holes) {
            if (one.drill <= 0) continue;
            Pad pad;
            pad.type = PadType::Mechanical, pad.shape = PadShape::Circle, pad.offset = point(one.at);
            pad.width = pad.height = pad.drill = toCoord(one.drill);
            made.pads.push_back(pad);
        }
        bool named = false;
        for (const Drawn& one : from.drawn) named = draw(one, from, made) || named;
        if (!named && !made.reference.empty() && !from.pattern.empty()) {
            // Where the reference stands these files do not say: over the part.
            FootprintGraphic text;
            text.kind = FootprintGraphic::Kind::Text, text.text = "${REFERENCE}", text.size = fromMm(1), text.width = fromMm(0.15);
            const bool upright = from.quarters % 2 != 0;
            text.a = {0, toCoord((upright ? from.width : from.height) / 2.0) + fromMm(0.8)};
            made.graphics.push_back(text);
        }
        if (made.pads.empty() && made.graphics.empty()) return;
        m_board.footprints.push_back(std::move(made));
    }

    // A drawing of a part; true when it is its reference.
    bool draw(const Drawn& from, const Part& part, Footprint& into) {
        FootprintGraphic made;
        switch (from.layer) {
        case 0: made.layer = DrawLayer::Silkscreen; break;
        case 1: case 18: made.layer = DrawLayer::Fabrication; break;
        case 2: made.layer = DrawLayer::Mask; break;
        case 3: made.layer = DrawLayer::Paste; break;
        case 9: case 16: made.layer = DrawLayer::Courtyard; break;
        default: made.layer = DrawLayer::Comments; break;
        }
        made.width = from.width > 0 ? toCoord(from.width) : fromMm(made.layer == DrawLayer::Silkscreen ? 0.15 : 0.05);
        // The size is that of the part as it lies on the board; the drawing is that of the part not turned.
        const bool upright = from.kind != 0 && part.quarters % 2 != 0;
        const double wide = upright ? part.height : part.width, high = upright ? part.width : part.height;
        const auto at = [&](Place p) { return Point{toCoord(p.x * wide / kNorm), toCoord(-p.y * high / kNorm)}; };
        const Point a = at(from.at[0]), b = at(from.at[1]), c = at(from.at[2]);
        const auto box = [&] { return std::vector<Point>{{a.x, a.y}, {b.x, a.y}, {b.x, b.y}, {a.x, b.y}}; };
        using Kind = FootprintGraphic::Kind;
        const bool filled = from.kind == 4 || from.kind == 5 || from.kind == 9;
        if (from.kind == 700 || from.kind == 7) {
            made.kind = Kind::Text, made.a = at(from.points.empty() ? from.at[0] : from.points[0]);
            made.size = heightOf(from.size > 0 ? from.size : 5), made.width = made.size / 8;
            made.text = from.kind == 700 ? "${REFERENCE}" : asUtf8(from.text);
            if (made.text.empty()) return false;
            into.graphics.push_back(made);
            return from.kind == 700;
        }
        if (from.kind == 1 && a != b) {
            made.kind = Kind::Line, made.a = a, made.b = b;
        } else if (from.kind == 2 || from.kind == 4) {
            if (a.x == b.x && a.y == b.y) return false;
            made.kind = Kind::Polygon, made.points = box(), made.filled = filled;
        } else if (from.kind == 3 || from.kind == 5) {
            made.filled = filled;
            const Coord w = std::abs(b.x - a.x), h = std::abs(b.y - a.y);
            if (w == 0 || h == 0) return false;
            if (std::abs(w - h) <= std::max(w, h) / 50) made.kind = Kind::Circle, made.a = {(a.x + b.x) / 2, (a.y + b.y) / 2}, made.radius = (w + h) / 4;
            else made.kind = Kind::Polygon, made.points = obround(a, b);
        } else if (from.kind == 6) {
            const Coord bow = arcBow(a, c, b);
            if (a == c) return false;
            made.kind = bow == 0 ? Kind::Line : Kind::Arc, made.a = a, made.b = c, made.radius = bow;
        } else if (from.kind == 8 || from.kind == 9) {
            std::vector<Point> run;
            for (const Place& p : from.points) if (const Point one = at(p); run.empty() || run.back() != one) run.push_back(one);
            if (from.kind == 9 && run.size() > 1 && run.front() == run.back()) run.pop_back();
            if (from.kind == 9 && run.size() >= 3) {
                made.kind = Kind::Polygon, made.points = run, made.filled = true;
            } else {
                made.kind = Kind::Line;
                for (std::size_t i = 1; i < run.size(); ++i) made.a = run[i - 1], made.b = run[i], into.graphics.push_back(made);
                return false;
            }
        } else {
            return false;
        }
        if (made.filled) made.width = 0;
        into.graphics.push_back(made);
        return false;
    }
    static std::vector<Point> obround(Point a, Point b) {
        const Point low{std::min(a.x, b.x), std::min(a.y, b.y)}, high{std::max(a.x, b.x), std::max(a.y, b.y)};
        const Coord r = std::min(high.x - low.x, high.y - low.y) / 2;
        std::vector<Point> ring;
        for (int i = 0; i < 48; ++i) {
            const double t = 2 * kPi * (i + 0.5) / 48;
            const Point middle{std::cos(t) > 0 ? high.x - r : low.x + r, std::sin(t) > 0 ? high.y - r : low.y + r};
            ring.push_back({middle.x + static_cast<Coord>(std::llround(static_cast<double>(r) * std::cos(t))), middle.y + static_cast<Coord>(std::llround(static_cast<double>(r) * std::sin(t)))});
        }
        return ring;
    }

    void copper() {
        const int last = m_board.copperLayers - 1;
        std::set<std::tuple<int, Coord, Coord>> made;
        for (const Via& via : m_board.vias) made.insert({via.net, via.position.x, via.position.y});
        std::set<std::tuple<int, Coord, Coord>> holes;   // pads that join the layers by themselves
        for (const Footprint& part : m_board.footprints) {
            for (const Pad& pad : part.pads) if (pad.type == PadType::ThroughHole) if (const Point at = footprintPoint(part, pad.offset); pad.net > 0) holes.insert({pad.net, at.x, at.y});
        }
        for (const NetIs& from : m_file.nets) {
            const int net = netOf(from.index);
            // The file marks both ends of a piece that was once on another layer; a via is where the copper of the net
            // changes the layer.
            std::map<std::pair<int, int>, std::set<int>> layers;
            for (const std::vector<Node>& chain : from.chains) {
                for (std::size_t i = 1; i < chain.size(); ++i) for (const Node* one : {&chain[i - 1], &chain[i]}) layers[{one->at.x, one->at.y}].insert(chain[i].layer);
            }
            for (const std::vector<Node>& chain : from.chains) {
                for (std::size_t i = 0; i < chain.size(); ++i) {
                    const Node& node = chain[i];
                    const Point at = point(node.at);
                    if (i > 0 && node.layer >= 0 && node.layer <= last) m_to.track(net, node.layer, {point(chain[i - 1].at), at}, toCoord(node.width > 0 ? node.width : chain[i - 1].width));
                    if (node.viaKind < 0 || node.viaDiameter <= 0 || node.viaDrill <= 0 || holes.count({net, at.x, at.y})) continue;
                    if (layers[{node.at.x, node.at.y}].size() < 2) continue;
                    if (!made.insert({net, at.x, at.y}).second) continue;
                    Via via;
                    via.net = net, via.position = at, via.diameter = toCoord(node.viaDiameter), via.drill = toCoord(node.viaDrill);
                    if (static_cast<std::size_t>(node.viaKind) < m_file.viaKinds.size()) {
                        const ViaKind kind = m_file.viaKinds[static_cast<std::size_t>(node.viaKind)];
                        const int top = std::min(kind.from, kind.to), low = std::max(kind.from, kind.to);
                        if (top >= 0 && low <= last && top < low && (top > 0 || low < last)) via.from = top, via.to = low;
                    }
                    m_board.vias.push_back(via);
                }
            }
        }
    }

    void pours() {
        const auto add = [&](Zone zone) {
            zone.minWidth = std::max(zone.minWidth, fromMm(0.1));
            m_board.zones.push_back(std::move(zone));
        };
        for (const Pour& from : m_file.pours) {
            if (from.corners.size() < 3 || from.layer < 0 || from.layer >= m_board.copperLayers) continue;
            if (netOf(from.net) == 0) {
                m_to.note("Poured areas without a net were left out.");
                continue;
            }
            Zone zone;
            zone.net = netOf(from.net), zone.layer = from.layer, zone.clearance = std::max<Coord>(toCoord(from.clearance), 0);
            zone.minWidth = std::min(toCoord(from.width), fromMm(0.3)), zone.keepIslands = !from.noIslands;
            zone.padConnection = from.spokes == 0 ? PadConnection::Solid : PadConnection::Thermal;
            zone.thermalGap = std::max(zone.clearance, fromMm(0.1));
            if (from.spokeWidth > 0) zone.spokeWidth = toCoord(from.spokeWidth);
            for (const Place& corner : from.corners) if (const Point p = point(corner); zone.outline.empty() || zone.outline.back() != p) zone.outline.push_back(p);
            while (zone.outline.size() > 1 && zone.outline.front() == zone.outline.back()) zone.outline.pop_back();
            if (zone.outline.size() >= 3) add(std::move(zone));
        }
        // A plane is a property of its layer.
        for (std::size_t i = 0; i < m_file.layers.size() && static_cast<int>(i) < m_board.copperLayers; ++i) {
            if (!m_file.layers[i].plane || netOf(m_file.layers[i].net) == 0) continue;
            Zone zone;
            zone.net = netOf(m_file.layers[i].net), zone.layer = static_cast<int>(i), zone.padConnection = PadConnection::Thermal;
            if (!m_to.closed.empty()) zone.outline = m_to.closed.front();
            add(std::move(zone));
        }
    }

    void words(const Words& from) {
        struct Is { DrawLayer layer; bool back; };
        static const Is layers[] = {{DrawLayer::Fabrication, false}, {DrawLayer::Silkscreen, false}, {DrawLayer::Mask, false}, {DrawLayer::Mask, true}, {DrawLayer::Silkscreen, true}, {DrawLayer::Fabrication, true}};
        if (from.layer < 0 || from.layer > 5) {
            m_to.note("Drawings and texts on layers of their own (notes, frames, drill legends) were left out.");
            return;
        }
        FootprintGraphic made;
        made.layer = layers[from.layer].layer, made.back = layers[from.layer].back;
        made.width = from.width > 0 ? std::max(toCoord(from.width), fromMm(0.03)) : fromMm(0.15);
        const Point a = point(from.from), b = point(from.to);
        using Kind = FootprintGraphic::Kind;
        const bool filled = from.kind == 3 || from.kind == 4;
        if (from.kind == 0) {
            if (a == b) return;
            made.kind = Kind::Line, made.a = a, made.b = b;
        } else if (from.kind >= 1 && from.kind <= 4) {
            const Coord w = std::abs(b.x - a.x), h = std::abs(b.y - a.y);
            if (w == 0 || h == 0) return;
            made.filled = filled;
            if (filled) made.width = 0;
            if (from.kind == 1 || from.kind == 3) made.kind = Kind::Polygon, made.points = {{a.x, a.y}, {b.x, a.y}, {b.x, b.y}, {a.x, b.y}};
            else if (std::abs(w - h) <= std::max(w, h) / 50) made.kind = Kind::Circle, made.a = {(a.x + b.x) / 2, (a.y + b.y) / 2}, made.radius = (w + h) / 4;
            else made.kind = Kind::Polygon, made.points = obround(a, b);
        } else if (from.kind == 6) {
            if (from.text.empty()) return;
            made.kind = Kind::Text, made.text = asUtf8(from.text), made.a = {(a.x + b.x) / 2, (a.y + b.y) / 2};
            made.rotation = 90 * (((from.quarters % 4) + 4) % 4);
            made.size = heightOf(from.size), made.width = made.size / 8;
        } else {
            m_to.note(from.kind == 7 ? "Pictures on the board were left out." : "Some drawings on the board were left out: their kind is not known.");
            return;
        }
        m_board.drawings.push_back(std::move(made));
    }

    void rules() {
        Rules& r = m_board.rules;
        const auto sane = [](int value) { return value > 0 && toCoord(value) >= fromMm(0.03) && toCoord(value) <= fromMm(20); };
        bool first = true;
        for (const ClassIs& from : m_file.classes) {
            if (first) {   // the usual one
                if (sane(from.width)) r.trackWidth = toCoord(from.width);
                if (sane(from.clearance)) r.clearance = toCoord(from.clearance);
                first = false;
                continue;
            }
            NetClass made;
            made.name = asUtf8(from.name);
            if (sane(from.width)) made.trackWidth = toCoord(from.width);
            if (sane(from.clearance)) made.clearance = toCoord(from.clearance);
            for (const int index : from.nets) if (netOf(index) > 0) made.patterns.push_back(m_board.nets[static_cast<std::size_t>(netOf(index))].name);
            if (!made.patterns.empty()) r.classes.push_back(std::move(made));
        }
        m_to.limits();
    }
};

}  // namespace

bool isDiptraceBoard(const std::string& head) { return head.size() > 8 && (head[0] == 7 || head[0] == 11) && head.compare(1, 7, "DTBOARD") == 0; }

void importDiptraceBoard(const std::string& bytes, Board& board, KicadProjectReport* report) {
    if (!isDiptraceBoard(bytes)) throw std::runtime_error("This is no board of DipTrace");
    File file(bytes);
    try {
        file.read();
    } catch (const Damaged&) {
        if (file.nets.empty()) throw std::runtime_error(file.in.version > 60 || file.in.version < 37 ? "This board was saved by a version of DipTrace that cannot be read. Save it in DipTrace 3 or 4 and import that file"
                                                                                                    : "The board of DipTrace cannot be read: the file is damaged");
    }
    intoBoard(board, report, [&](Board& made, KicadProjectReport* told) {
        TextBoard to(made, told);
        Maker(file, to).make();
        to.finish();
        to.joinWhole();
    });
}

}  // namespace ctrleda::io
