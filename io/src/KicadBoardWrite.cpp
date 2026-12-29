// A board as a .kicad_pcb, its rules as .kicad_pro and .kicad_dru.
#include <algorithm>
#include <filesystem>
#include <map>
#include <sstream>

#include <nlohmann/json.hpp>

#include "KicadChecks.h"
#include "KicadWrite.h"
#include "ctrleda/core/BoardShape.h"
#include "ctrleda/core/Schematic.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/KicadExport.h"

namespace ctrleda::io {

using namespace core;
using nlohmann::json;
using kicad::itemName, kicad::mm, kicad::number, kicad::Out, kicad::quoted, kicad::turn;

namespace {

class BoardWriter {
public:
    BoardWriter(const Board& board, Out& out, const std::map<std::string, kicad::Placed>& parts, const std::set<std::string>& everywhere)
        : m_board(board), m_out(out), m_parts(parts), m_everywhere(everywhere) {
        Coord left = 0, top = 0;
        bool any = false;
        const auto see = [&](Point p) { left = any ? std::min(left, p.x) : p.x, top = any ? std::max(top, p.y) : p.y, any = true; };
        for (Point p : board.outline) see(p);
        if (!any) for (const Footprint& part : board.footprints) see(part.position);
        // The upper left corner of the board 50 mm from the edges of the sheet.
        m_x = fromMm(50) - left, m_y = fromMm(50) + top;
    }

    std::string write() {
        const int v = m_out.version;
        m_file << "(kicad_pcb (version " << (v >= 9 ? "20241229" : v == 8 ? "20240108" : v == 7 ? "20221018" : "20211014") << ") " << (v >= 8 ? "(generator \"pcbnew\")" : "(generator pcbnew)");
        if (v >= 8) m_file << " (generator_version \"" << v << ".0\")";
        m_file << "\n  (general (thickness " << mm(m_board.thickness) << "))\n  (paper \"" << paper() << "\")\n";
        title();
        layers();
        setup();
        m_file << "  (net 0 \"\")\n";
        for (std::size_t i = 1; i < m_board.nets.size(); ++i) m_file << "  (net " << i << " " << quoted(netOf(static_cast<int>(i))) << ")\n";
        for (std::size_t i = 0; i < m_board.footprints.size(); ++i) footprint(m_board.footprints[i], i);
        outline(m_board.outline, "outline");
        for (std::size_t i = 0; i < m_board.cutouts.size(); ++i) outline(m_board.cutouts[i], "cutout" + std::to_string(i));
        for (std::size_t i = 0; i < m_board.drawings.size(); ++i) {
            const FootprintGraphic& drawing = m_board.drawings[i];
            const std::string id = "drawing" + std::to_string(i);
            graphic(drawing, "gr", id, drawing.back, [this](Point p) { return at(p); }, 0, false);
            if (drawing.group) m_groups[drawing.group].push_back(id);
        }
        copper();
        for (std::size_t i = 0; i < m_board.zones.size(); ++i) zone(m_board.zones[i], i);
        for (std::size_t i = 0; i < m_board.keepouts.size(); ++i) keepout(m_board.keepouts[i], i);
        for (std::size_t i = 0; i < m_board.ruleAreas.size(); ++i) ruleArea(m_board.ruleAreas[i], i);
        groups();
        m_file << ")\n";
        if (!m_board.parts.empty()) m_out.note("Enclosures and mechanical parts are not in the files of KiCad.");
        if (!m_board.barcodes.empty()) m_out.note("Barcodes are written as drawings.");
        if (!m_board.layerDimensions.empty()) m_out.note("Dimensions are written as lines and texts.");
        return m_file.str();
    }

private:
    std::string xy(Point p) const { return mm(p.x) + " " + mm(p.y); }
    // A place of the board in the file, whose Y points down.
    Point at(Point p) const { return {p.x + m_x, m_y - p.y}; }
    std::string netOf(int net) const {
        return net > 0 && net < static_cast<int>(m_board.nets.size()) ? kicad::netName(m_board, m_board.nets[static_cast<std::size_t>(net)].name, m_everywhere) : std::string();
    }
    std::string yes(const char* word) const { return Out::flag(word, m_out.version >= 8); }

    std::string bracketed(const char* word) const { return std::string(" (") + word + (m_out.version >= 8 ? " yes)" : ")"); }

    std::string paper() const {
        double width = 0, height = 0;
        for (Point p : m_board.outline) width = std::max(width, toMm(at(p).x) + 50), height = std::max(height, toMm(at(p).y) + 50);
        for (const auto& [name, w, h] : {std::tuple{"A4", 297.0, 210.0}, {"A3", 420.0, 297.0}, {"A2", 594.0, 420.0}, {"A1", 841.0, 594.0}}) if (width <= w && height <= h) return name;
        return "A0";
    }

    void title() {
        const SheetInfo& sheet = m_board.schematic.sheet;
        m_file << "  (title_block (title " << quoted(sheet.title.empty() ? m_board.name : sheet.title) << ")";
        if (!sheet.date.empty()) m_file << " (date " << quoted(sheet.date) << ")";
        if (!sheet.revision.empty()) m_file << " (rev " << quoted(sheet.revision) << ")";
        if (!sheet.company.empty()) m_file << " (company " << quoted(sheet.company) << ")";
        for (std::size_t i = 0; i < sheet.comments.size(); ++i) if (!sheet.comments[i].empty()) m_file << " (comment " << i + 1 << " " << quoted(sheet.comments[i]) << ")";
        m_file << ")\n";
    }

    void layers() {
        const bool nine = m_out.version >= 9;
        m_file << "  (layers\n";
        for (int i = 0; i < m_board.copperLayers; ++i) {
            const bool last = i == m_board.copperLayers - 1;
            m_file << "    (" << (i == 0 ? 0 : last ? (nine ? 2 : 31) : nine ? 2 + 2 * i : i) << " " << quoted(m_board.layerName(i)) << " signal)\n";
        }
        struct Named { int before, since; const char* name; const char* shown; };
        static const Named others[] = {{32, 11, "B.Adhes", "B.Adhesive"}, {33, 9, "F.Adhes", "F.Adhesive"}, {34, 15, "B.Paste", nullptr}, {35, 13, "F.Paste", nullptr}, {36, 7, "B.SilkS", "B.Silkscreen"}, {37, 5, "F.SilkS", "F.Silkscreen"},
                                       {38, 3, "B.Mask", nullptr}, {39, 1, "F.Mask", nullptr}, {40, 17, "Dwgs.User", "User.Drawings"}, {41, 19, "Cmts.User", "User.Comments"}, {42, 21, "Eco1.User", "User.Eco1"}, {43, 23, "Eco2.User", "User.Eco2"},
                                       {44, 25, "Edge.Cuts", nullptr}, {45, 27, "Margin", nullptr}, {46, 29, "B.CrtYd", "B.Courtyard"}, {47, 31, "F.CrtYd", "F.Courtyard"}, {48, 33, "B.Fab", nullptr}, {49, 35, "F.Fab", nullptr}};
        for (const Named& one : others) m_file << "    (" << (nine ? one.since : one.before) << " \"" << one.name << "\" user" << (one.shown ? " \"" + std::string(one.shown) + "\"" : "") << ")\n";
        m_file << "  )\n";
    }

    void setup() {
        const Rules& rules = m_board.rules;
        m_file << "  (setup\n    (stackup\n      (layer \"F.SilkS\" (type \"Top Silk Screen\"))\n      (layer \"F.Paste\" (type \"Top Solder Paste\"))\n      (layer \"F.Mask\" (type \"Top Solder Mask\") (thickness 0.01))\n";
        int copper = 0, between = 0;
        for (const Board::StackLayer& layer : stackupOf(m_board)) {
            if (layer.copper) {
                m_file << "      (layer " << quoted(m_board.layerName(copper++)) << " (type \"copper\") (thickness " << mm(layer.thickness) << "))\n";
            } else {
                const bool prepreg = layer.name.find("repreg") != std::string::npos;
                m_file << "      (layer \"dielectric " << ++between << "\" (type \"" << (prepreg ? "prepreg" : "core") << "\") (thickness " << mm(layer.thickness) << ") (material " << quoted(layer.name.empty() || layer.name == "prepreg" || layer.name == "core" ? std::string("FR4") : layer.name) << ") (epsilon_r "
                       << number(layer.epsilon > 0 ? layer.epsilon : 4.5) << ")";
                // Without a loss tangent KiCad takes its own for FR4 (0.02).
                if (layer.loss > 0) m_file << " (loss_tangent " << number(layer.loss) << ")";
                m_file << ")\n";
                if (layer.measuredAt > 0) m_out.note("How the dielectrics change with the frequency needs KiCad 11 and was left out.");
            }
        }
        m_file << "      (layer \"B.Mask\" (type \"Bottom Solder Mask\") (thickness 0.01))\n      (layer \"B.Paste\" (type \"Bottom Solder Paste\"))\n      (layer \"B.SilkS\" (type \"Bottom Silk Screen\"))\n"
               << "      (copper_finish \"None\") (dielectric_constraints no)\n    )\n"
               << "    (pad_to_mask_clearance " << mm(rules.maskExpansion) << ")\n    (solder_mask_min_width " << mm(rules.maskBridge) << ")\n    (pad_to_paste_clearance " << mm(-rules.pasteShrink) << ")\n";
        if (m_out.version >= 7) m_file << "    (allow_soldermask_bridges_in_footprints " << (rules.maskBridgesInParts ? "yes" : "no") << ")\n";
        if (m_out.version >= 9) m_file << "    (tenting" << (rules.viasCovered ? " front back" : " none") << ")\n";
        m_file << "    (grid_origin " << xy(at(m_board.gridOrigin)) << ")\n    (pcbplotparams (viasonmask " << (m_out.version >= 8 ? (rules.viasCovered ? "no" : "yes") : rules.viasCovered ? "false" : "true") << "))\n  )\n";
    }

    std::string stroke(Coord width) const {
        return m_out.version >= 7 ? " (stroke (width " + mm(width) + ") (type solid))" : " (width " + mm(width) + ")";
    }
    std::string fill(bool filled) const {
        return m_out.version >= 9 ? (filled ? " (fill yes)" : " (fill no)") : filled ? " (fill solid)" : " (fill none)";
    }

    // (effects ...) of a text that lies on the back or not.
    std::string effects(const FootprintGraphic& text, bool back) const {
        std::ostringstream made;
        const bool outlines = !text.font.empty();
        const double wide = toMm(text.size) * text.stretch / (outlines ? 1 : 0.85);
        made << " (effects (font";
        if (outlines && m_out.version >= 7) made << " (face " << quoted(text.font) << ")";
        made << " (size " << mm(text.size) << " " << number(wide) << ") (thickness " << mm(textPenWidth(text)) << "))";
        std::string justify;
        if (text.align) justify += text.align < 0 ? " left" : " right";
        if (text.valign) justify += text.valign < 0 ? " bottom" : " top";
        if (back != text.mirrored) justify += " mirror";
        if (!justify.empty()) made << " (justify" << justify << ")";
        made << ")";
        return made.str();
    }

    // A drawing of the board ("gr") or of a footprint ("fp"). `back`: the side of the board it lies on. `flipped`: a
    // footprint on the back, whose drawings stand in the file as they lie on the board.
    template <class Place>
    void graphic(const FootprintGraphic& g, const std::string& kind, const std::string& id, bool back, const Place& place, double turned, bool flipped, const std::string& role = {}) {
        // The outline and the cutouts are written as they are here; a second line on their layer would cut once more.
        if (g.layer == DrawLayer::Edge) m_out.note("Lines on the edge layer beside the outline of the board are written on the layer of drawings.");
        const std::string layer = " (layer \"" + drawLayerName(g.layer == DrawLayer::Edge ? DrawLayer::Drawings : g.layer, back) + "\")", in = kind == "fp" ? "    " : "  ";
        const Coord width = g.width > 0 ? g.width : g.filled ? 0 : fromMm(0.12);
        const std::string last = m_out.id(id) + ")\n";
        switch (g.kind) {
            case FootprintGraphic::Kind::Line:
                m_file << in << "(" << kind << "_line (start " << xy(place(g.a)) << ") (end " << xy(place(g.b)) << ")" << stroke(width) << layer << last;
                break;
            case FootprintGraphic::Kind::Circle:
                m_file << in << "(" << kind << "_circle (center " << xy(place(g.a)) << ") (end " << xy(place({g.a.x + g.radius, g.a.y})) << ")" << stroke(width) << fill(g.filled) << layer << last;
                break;
            case FootprintGraphic::Kind::Arc:
                m_file << in << "(" << kind << "_arc (start " << xy(place(g.a)) << ") (mid " << xy(place(arcMiddle(g.a, g.b, g.radius))) << ") (end " << xy(place(g.b)) << ")" << stroke(width) << layer << last;
                break;
            case FootprintGraphic::Kind::Polygon:
                m_file << in << "(" << kind << "_poly" << points(g.points, place) << stroke(width) << fill(g.filled) << layer << last;
                break;
            case FootprintGraphic::Kind::Text: {
                const std::string at = " (at " + xy(place(g.a)) + " " + number(turn(g.rotation + turned)) + ")";
                if (!role.empty() && m_out.version >= 8) {
                    m_file << in << "(property \"" << (role == "reference" ? "Reference" : "Value") << "\" " << quoted(m_roleText) << at << layer << m_out.id(id) << effects(g, back) << ")\n";
                } else {
                    m_file << in << "(" << kind << "_text " << (kind == "fp" ? (role.empty() ? "user" : role) + " " : "") << quoted(role.empty() ? g.text : m_roleText) << at << layer;
                    if (m_out.version >= 8) m_file << m_out.id(id) << effects(g, back) << ")\n";
                    else m_file << effects(g, back) << last;
                }
                break;
            }
        }
        (void)flipped;
    }

    template <class Place>
    std::string points(const std::vector<Point>& list, const Place& place) const {
        std::string made = " (pts";
        for (Point p : list) made += " (xy " + xy(place(p)) + ")";
        return made + ")";
    }

    void outline(const std::vector<Point>& ring, const std::string& id) {
        if (ring.size() < 3) return;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            m_file << "  (gr_line (start " << xy(at(ring[i])) << ") (end " << xy(at(ring[(i + 1) % ring.size()])) << ")" << stroke(fromMm(0.1)) << " (layer \"Edge.Cuts\")" << m_out.id(id + "." + std::to_string(i)) << ")\n";
        }
    }

    // Corners around the middle of a pad, as the file has them.
    static std::vector<Point> corners(const std::vector<Point>& outline, bool flipped) {
        std::vector<Point> made;
        for (Point p : outline) made.push_back({flipped ? -p.x : p.x, -p.y});
        return made;
    }
    std::string shape(PadShape kind, Coord width, Coord height, double ratio, const std::vector<Point>& ring, bool flipped, std::string& size) const {
        size = " (size " + mm(width) + " " + mm(height) + ")";
        switch (kind) {
            case PadShape::Circle: return "circle";
            case PadShape::Oval: return "oval";
            case PadShape::RoundRect: size += " (roundrect_rratio " + number(ratio) + ")"; return "roundrect";
            case PadShape::Polygon: break;
            default: return "rect";
        }
        // Its own shape round a small land in the middle, which must not stand out of it.
        double room = 1e300;
        bool in = false;
        for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
            const Vec2 a = toVec(ring[j]), b = toVec(ring[i]);
            const double dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
            const double t = length > 0 ? std::clamp(-(a.x * dx + a.y * dy) / length, 0.0, 1.0) : 0;
            room = std::min(room, std::hypot(a.x + t * dx, a.y + t * dy));
            if ((a.y > 0) != (b.y > 0) && 0 < (b.x - a.x) * (0 - a.y) / (b.y - a.y) + a.x) in = !in;
        }
        const Coord land = in ? std::max<Coord>(10'000, static_cast<Coord>(room * 1.98)) : 10'000;
        size = " (size " + mm(land) + " " + mm(land) + ") (options (clearance outline) (anchor circle)) (primitives (gr_poly" + points(corners(ring, flipped), [](Point p) { return p; }) + " (width 0) (fill yes)))";
        return "custom";
    }

    void pad(const Footprint& part, const Pad& there, std::size_t index, const std::string& id) {
        const bool flipped = part.side == Side::Back, hole = there.type != PadType::Smd;
        // The file counts from the front of the board, a pad here from the side of its part.
        Pad one = there;
        if (const auto far = there.forms.find(kFarForm); flipped && far != there.forms.end() && m_out.version >= 9 && far->second.width > 0) {
            const PadForm near{there.shape, there.width, there.height, there.cornerRatio, there.outline};
            one.shape = far->second.shape, one.width = far->second.width, one.height = far->second.height, one.cornerRatio = far->second.cornerRatio, one.outline = far->second.outline;
            one.forms[kFarForm] = near, one.forms.emplace(kInnerForms, near);
        }
        std::string size;
        const std::string form = shape(one.shape, one.width, one.height, one.cornerRatio, one.outline, flipped, size);
        const double angle = turn(flipped ? part.rotation - one.rotation : part.rotation + one.rotation);
        const Point offset{flipped ? -one.offset.x : one.offset.x, -one.offset.y};
        // The size comes first, what a custom shape says more after the layers.
        const std::size_t cut = size.find(" (", 2);
        const std::string plain = size.substr(0, cut), more = cut == std::string::npos ? std::string() : size.substr(cut);
        m_file << "    (pad " << quoted(one.name) << (one.type == PadType::Smd ? " smd " : one.type == PadType::Mechanical ? " np_thru_hole " : " thru_hole ") << form << " (at " << xy(offset);
        if (angle != 0) m_file << " " << number(angle);
        m_file << ")" << plain;
        if (one.drill > 0) m_file << (one.drillHeight > 0 && one.drillHeight != one.drill ? " (drill oval " + mm(one.drill) + " " + mm(one.drillHeight) + ")" : " (drill " + mm(one.drill) + ")");
        static const std::map<PadUse, std::pair<const char*, int>> uses = {{PadUse::Bga, {"pad_prop_bga", 6}}, {PadUse::FiducialOfPart, {"pad_prop_fiducial_loc", 6}}, {PadUse::FiducialOfBoard, {"pad_prop_fiducial_glob", 6}}, {PadUse::TestPoint, {"pad_prop_testpoint", 6}},
                                                                           {PadUse::Heat, {"pad_prop_heatsink", 6}}, {PadUse::Castellated, {"pad_prop_castellated", 6}}, {PadUse::Mechanical, {"pad_prop_mechanical", 9}}};
        if (const auto use = uses.find(one.use); use != uses.end() && m_out.version >= use->second.second) m_file << " (property " << use->second.first << ")";
        const bool back = flipped != one.opposite;
        const Coord most = std::max(one.width, one.height);
        const bool mask = !(one.maskExpansion && *one.maskExpansion <= -most);
        const std::string side = back ? "\"B." : "\"F.";
        m_file << " (layers " << (hole ? "\"*.Cu\"" : side + "Cu\"");
        if (!hole && m_board.hasPaste(part, one)) m_file << " " << side << "Paste\"";
        if (mask) m_file << (hole ? " \"*.Mask\"" : " " + side + "Mask\"");
        m_file << ")";
        if (one.type == PadType::ThroughHole && (one.innerWhereUsed || m_out.version >= 8)) {
            if (one.innerWhereUsed) m_file << bracketed("remove_unused_layers"); else m_file << " (remove_unused_layers no)";
        }
        m_file << more;
        if (one.net > 0) m_file << " (net " << one.net << " " << quoted(netOf(one.net)) << ")";
        if (one.dieLength > 0) m_file << " (die_length " << mm(one.dieLength) << ")";
        if (one.dieDelay > 0) m_out.note("The time a signal takes inside a package is not in these files; its length is.");
        if (mask && one.maskExpansion) m_file << " (solder_mask_margin " << mm(*one.maskExpansion) << ")";
        if (one.pasteShrink && !one.noPaste) m_file << " (solder_paste_margin " << mm(-*one.pasteShrink) << ")";
        if (one.clearance) m_file << " (clearance " << mm(*one.clearance) << ")";
        if (one.pour) m_file << " (zone_connect " << (*one.pour == PadConnection::None ? 0 : *one.pour == PadConnection::Solid ? 2 : 1) << ")";
        if (!one.forms.empty()) {
            if (m_out.version >= 9) padstack(one, flipped);
            else m_out.note("Pads with another copper on other layers need KiCad 9: here they have one form on all.");
        }
        m_file << m_out.id(id + ".pad" + std::to_string(index)) << ")\n";
    }

    // The far side and the inner layers, counted from the side of the part here and from the front there.
    void padstack(const Pad& one, bool flipped) {
        const bool each = std::any_of(one.forms.begin(), one.forms.end(), [](const auto& form) { return form.first > 0; });
        m_file << " (padstack (mode " << (each ? "custom" : "front_inner_back") << ")";
        const auto layer = [&](const std::string& name, const PadForm& form) {
            std::string size;
            if (form.width <= 0) m_out.note("Pads without copper on a layer: KiCad draws them where they are used.");
            const std::string kind = shape(form.width > 0 ? form.shape : PadShape::Circle, form.width > 0 ? form.width : one.drill, form.width > 0 ? form.height : one.drill, form.cornerRatio, form.outline, flipped, size);
            m_file << " (layer " << quoted(name) << " (shape " << kind << ")" << size << ")";
        };
        const PadForm usual{one.shape, one.width, one.height, one.cornerRatio, one.outline};
        const auto inner = one.forms.find(kInnerForms), far = one.forms.find(kFarForm);
        if (each) {
            for (int i = 1; i < m_board.copperLayers - 1; ++i) {
                const auto own = one.forms.find(flipped ? m_board.copperLayers - 1 - i : i);
                layer(m_board.layerName(i), own != one.forms.end() ? own->second : inner != one.forms.end() ? inner->second : usual);
            }
        } else {
            layer("Inner", inner != one.forms.end() ? inner->second : usual);
        }
        layer("B.Cu", far != one.forms.end() ? far->second : usual);
        m_file << ")";
    }

    void footprint(const Footprint& part, std::size_t index) {
        const int v = m_out.version;
        const bool flipped = part.side == Side::Back;
        const std::string id = "footprint." + (part.reference.empty() ? std::to_string(index) : part.reference);
        m_file << "  (footprint " << quoted("ctrlEDA:" + itemName(part.name));
        if (part.locked) m_file << yes("locked");
        m_file << " (layer \"" << (flipped ? "B.Cu" : "F.Cu") << "\")" << m_out.id(id) << "\n    (at " << xy(at(part.position));
        if (turn(part.rotation) != 0) m_file << " " << number(turn(part.rotation));
        m_file << ")\n";
        // Points of the part: in the file they stand as they lie on the board before it is turned.
        const auto place = [flipped](Point p) { return Point{flipped ? -p.x : p.x, -p.y}; };
        // The reference and the value have texts of their own in KiCad; where the part shows none, a hidden one.
        const FootprintGraphic *reference = nullptr, *value = nullptr;
        for (const FootprintGraphic& g : part.graphics) {
            if (g.kind != FootprintGraphic::Kind::Text) continue;
            if (g.text == "${REFERENCE}" && (!reference || (reference->layer != DrawLayer::Silkscreen && g.layer == DrawLayer::Silkscreen))) reference = &g;
            if (g.text == "${VALUE}" && !value) value = &g;
        }
        const auto role = [&](const FootprintGraphic* g, const char* which, const std::string& text) {
            m_roleText = text;
            const bool hidden = !g || (g->layer == DrawLayer::Silkscreen && part.silk != SilkShown::All);
            if (!hidden) {
                graphic(*g, "fp", id + "." + which, flipped != g->back, place, part.rotation, flipped, which);
                return;
            }
            const std::string layer = std::string(which) == "reference" ? (flipped ? "B.SilkS" : "F.SilkS") : flipped ? "B.Fab" : "F.Fab";
            const std::string effects = " (effects (font (size 1 1) (thickness 0.15))" + std::string(flipped ? " (justify mirror)" : "") + ")";
            if (v >= 8) m_file << "    (property \"" << (std::string(which) == "reference" ? "Reference" : "Value") << "\" " << quoted(text) << " (at 0 0 " << number(turn(part.rotation)) << ") (layer \"" << layer << "\") (hide yes)" << m_out.id(id + "." + which) << effects << ")\n";
            else m_file << "    (fp_text " << which << " " << quoted(text) << " (at 0 0 " << number(turn(part.rotation)) << ") (layer \"" << layer << "\") hide" << effects << m_out.id(id + "." + which) << ")\n";
        };
        role(reference, "reference", part.reference), role(value, "value", part.value);
        const auto property = [&](const std::string& name, const std::string& text) {
            if (v >= 8) m_file << "    (property " << quoted(name) << " " << quoted(text) << " (at 0 0 0) (layer \"" << (flipped ? "B.Fab" : "F.Fab") << "\") (hide yes)" << m_out.id(id + ".field." + name) << " (effects (font (size 1.27 1.27) (thickness 0.15))))\n";
            else m_file << "    (property " << quoted(name) << " " << quoted(text) << ")\n";
        };
        for (const auto& [name, text] : part.fields) if (!text.empty()) property(kicad::fieldName(name), text);
        if (const auto placed = m_parts.find(part.reference); placed != m_parts.end()) {
            m_file << "    (path " << quoted(placed->second.path) << ")\n";
            if (v >= 7) m_file << "    (sheetname " << quoted(placed->second.sheetName) << ") (sheetfile " << quoted(placed->second.sheetFile) << ")\n";
        }
        if (part.maskExpansion) m_file << "    (solder_mask_margin " << mm(*part.maskExpansion) << ")\n";
        if (part.pasteShrink) m_file << "    (solder_paste_margin " << mm(-*part.pasteShrink) << ")\n";
        const bool through = part.mounting == Mounting::ThroughHole || (part.mounting == Mounting::Unsaid && std::any_of(part.pads.begin(), part.pads.end(), [](const Pad& p) { return p.type == PadType::ThroughHole; }));
        const bool surface = part.mounting == Mounting::Surface || (part.mounting == Mounting::Unsaid && !through && !part.pads.empty());
        std::string attributes = through ? " through_hole" : surface ? " smd" : "";
        if (m_board.schematic.findSymbol(part.reference) < 0 && !m_parts.count(part.reference)) attributes += " board_only";
        if (part.maskBridges && v >= 7) attributes += " allow_soldermask_bridges";
        if (part.doNotPlace) attributes += v >= 8 ? " dnp" : " exclude_from_pos_files exclude_from_bom";
        if (!attributes.empty()) m_file << "    (attr" << attributes << ")\n";
        if (!part.netTies.empty()) {
            if (v >= 7) {
                m_file << "    (net_tie_pad_groups";
                for (const auto& tie : part.netTies) m_file << " " << quoted(netTiesText({tie}));
                m_file << ")\n";
            } else {
                m_out.note("Net ties need KiCad 7: here their nets touch.");
            }
        }
        if (!part.jumpers.empty() || part.sameNamesJoined) m_out.note("Pads a part joins inside itself need KiCad 10: here a track between them is asked for.");
        for (std::size_t i = 0; i < part.graphics.size(); ++i) {
            const FootprintGraphic& g = part.graphics[i];
            if (&g == reference || &g == value) continue;
            if (g.layer == DrawLayer::Silkscreen && (part.silk == SilkShown::None || (part.silk == SilkShown::NoTexts && g.kind == FootprintGraphic::Kind::Text))) continue;
            graphic(g, "fp", id + ".g" + std::to_string(i), flipped != g.back, place, part.rotation, flipped);
        }
        for (std::size_t i = 0; i < part.pads.size(); ++i) pad(part, part.pads[i], i, id);
        const auto model = [&](const std::string& name, const ModelPlacement& p) {
            const auto three = [](const double* of) { return " (xyz " + number(of[0]) + " " + number(of[1]) + " " + number(of[2]) + ")"; };
            // Only a file KiCad could find; a model of our libraries is no file.
            if (name.find('/') == std::string::npos && name.find('\\') == std::string::npos && name.find(".st") == std::string::npos && name.find(".wrl") == std::string::npos) {
                m_out.note("3D models of the libraries are not in the files of KiCad.");
                return;
            }
            m_file << "    (model " << quoted(name) << " (offset" << three(p.offset) << ") (scale" << three(p.scale) << ") (rotate" << three(p.rotate) << "))\n";
        };
        if (!part.modelName.empty()) model(part.modelName, part.modelPlacement);
        for (const auto& more : part.furtherModels) model(more.name, more.placement);
        m_file << "  )\n";
        if (part.group) m_groups[part.group].push_back(id);
    }

    void copper() {
        bool teardrops = false;
        for (std::size_t i = 0; i < m_board.tracks.size(); ++i) {
            const Track& track = m_board.tracks[i];
            if (track.teardrop) {
                teardrops = true;
                continue;
            }
            const std::string id = "track" + std::to_string(i);
            const std::string held = track.locked && m_out.version < 8 ? " locked" : "";
            if (track.bow) m_file << "  (arc" << held << " (start " << xy(at(track.a)) << ") (mid " << xy(at(arcMiddle(track.a, track.b, track.bow))) << ") (end " << xy(at(track.b)) << ")";
            else m_file << "  (segment" << held << " (start " << xy(at(track.a)) << ") (end " << xy(at(track.b)) << ")";
            m_file << " (width " << mm(track.width) << ")";
            m_file << " (layer " << quoted(m_board.layerName(track.layer)) << ")";
            if (track.locked && m_out.version >= 8) m_file << " (locked yes)";
            m_file << " (net " << track.net << ")" << m_out.id(id) << ")\n";
            if (track.group) m_groups[track.group].push_back(id);
        }
        if (teardrops) m_out.note("Teardrops are left out: KiCad makes its own (Edit > Edit Teardrops).");
        const int last = m_board.copperLayers - 1;
        for (std::size_t i = 0; i < m_board.vias.size(); ++i) {
            const Via& via = m_board.vias[i];
            const int from = via.from, to = via.to < 0 ? last : via.to;
            const bool through = from == 0 && to == last;
            const Rules& rules = m_board.rules;
            const bool micro = !through && to - from == 1 && rules.microViaDiameter > 0 && via.diameter <= rules.microViaDiameter;
            const std::string id = "via" + std::to_string(i);
            m_file << "  (via" << (through ? "" : micro ? " micro" : " blind") << (via.locked && m_out.version < 8 ? " locked" : "") << " (at " << xy(at(via.position)) << ") (size " << mm(via.diameter) << ") (drill " << mm(via.drill) << ") (layers "
                   << quoted(m_board.layerName(from)) << " " << quoted(m_board.layerName(to)) << ")" << (via.locked && m_out.version >= 8 ? " (locked yes)" : "");
            if (via.innerWhereUsed) m_file << bracketed("remove_unused_layers") << bracketed("keep_end_layers");
            if (!via.sizes.empty()) {
                if (m_out.version >= 9) {
                    const bool each = std::any_of(via.sizes.begin(), via.sizes.end(), [](const auto& s) { return s.first > 0; });
                    const auto sizeOn = [&](int key, int other) { auto own = via.sizes.find(key); if (own == via.sizes.end() && other) own = via.sizes.find(other); return own == via.sizes.end() || own->second <= 0 ? via.diameter : own->second; };
                    m_file << " (padstack (mode " << (each ? "custom" : "front_inner_back") << ")";
                    if (each) for (int l = 1; l < last; ++l) m_file << " (layer " << quoted(m_board.layerName(l)) << " (size " << mm(sizeOn(l, kInnerForms)) << "))";
                    else m_file << " (layer \"Inner\" (size " << mm(sizeOn(kInnerForms, 0)) << "))";
                    m_file << " (layer \"B.Cu\" (size " << mm(sizeOn(kFarForm, 0)) << ")))";
                } else {
                    m_out.note("Vias of another size on other layers need KiCad 9: here they have one size.");
                }
            }
            if (via.backDrill > 0) m_out.note("Back drills need KiCad 10 and were left out.");
            m_file << " (net " << via.net << ")" << m_out.id(id) << ")\n";
            if (via.group) m_groups[via.group].push_back(id);
        }
    }

    std::vector<Point> whole() const { return m_board.outline; }

    void zone(const Zone& zone, std::size_t index) {
        const std::string id = "zone" + std::to_string(index);
        const std::vector<Point> ring = zone.outline.size() >= 3 ? zone.outline : whole();
        if (ring.size() < 3) return;
        if (zone.thieving) {
            m_out.note("Copper thieving is left out.");
            return;
        }
        const std::string layer = " (layer " + quoted(m_board.layerName(zone.layer)) + ")";
        if (zone.solid) {
            // Copper drawn as it is: a shape on the layer, of a net since KiCad 8.
            m_file << "  (gr_poly" << points(ring, [this](Point p) { return at(p); }) << stroke(0) << fill(true) << layer;
            if (zone.net > 0) {
                if (m_out.version >= 8) m_file << " (net " << zone.net << ")";
                else m_out.note("Shapes drawn in copper have a net since KiCad 8: here they have none.");
            }
            m_file << m_out.id(id) << ")\n";
        } else {
            m_file << "  (zone (net " << zone.net << ") (net_name " << quoted(netOf(zone.net)) << ")" << layer << m_out.id(id);
            if (!zone.name.empty()) m_file << " (name " << quoted(zone.name) << ")";
            m_file << " (hatch edge 0.5)";
            if (zone.priority > 0) m_file << " (priority " << zone.priority << ")";
            m_file << "\n    (connect_pads" << (zone.padConnection == PadConnection::Solid ? " yes" : zone.padConnection == PadConnection::None ? " no" : "") << " (clearance " << mm(zone.clearance) << "))\n    (min_thickness " << mm(zone.minWidth) << ")";
            if (m_out.version < 9) m_file << " (filled_areas_thickness no)";
            m_file << "\n    (fill yes";
            if (zone.hatched) m_file << " (mode hatch)";
            m_file << " (thermal_gap " << mm(zone.thermalGap) << ") (thermal_bridge_width " << mm(std::max(zone.spokeWidth, zone.minWidth)) << ")";
            if (zone.keepIslands) m_file << " (island_removal_mode 1)";
            if (zone.hatched) m_file << " (hatch_thickness " << mm(zone.hatchWidth) << ") (hatch_gap " << mm(zone.hatchGap) << ") (hatch_orientation " << number(zone.hatchAngle) << ") (hatch_border_algorithm hatch_thickness) (hatch_min_hole_area 0.3)";
            m_file << ")\n    (polygon" << points(ring, [this](Point p) { return at(p); }) << "))\n";
            m_poured = true;
        }
        if (zone.group) m_groups[zone.group].push_back(id);
    }

    void forbidden(const std::vector<Point>& ring, int layer, const std::string& name, const std::string& id, bool tracks, bool vias, bool pour, bool parts) {
        const auto word = [](bool no) { return no ? "not_allowed" : "allowed"; };
        m_file << "  (zone (net 0) (net_name \"\") " << (layer < 0 ? "(layers \"*.Cu\")" : "(layer " + quoted(m_board.layerName(layer)) + ")") << m_out.id(id);
        if (!name.empty()) m_file << " (name " << quoted(name) << ")";
        m_file << " (hatch edge 0.5)\n    (connect_pads (clearance 0)) (min_thickness 0.25)\n    (keepout (tracks " << word(tracks) << ") (vias " << word(vias) << ") (pads allowed) (copperpour " << word(pour) << ") (footprints " << word(parts)
               << "))\n    (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))\n    (polygon" << points(ring, [this](Point p) { return at(p); }) << "))\n";
    }
    void keepout(const Keepout& area, std::size_t index) {
        if (area.outline.size() < 3) return;
        const std::string id = "keepout" + std::to_string(index);
        forbidden(area.outline, area.layer, {}, id, area.keepsTracks(), area.keepsVias(), area.copper, area.parts);
        if (area.group) m_groups[area.group].push_back(id);
    }
    void ruleArea(const RuleArea& area, std::size_t index) {
        if (area.outline.size() < 3) return;
        const std::string id = "area" + std::to_string(index);
        forbidden(area.outline, area.layer, area.name.empty() ? "area " + std::to_string(index + 1) : area.name, id, false, false, false, false);
        if (area.group) m_groups[area.group].push_back(id);
    }

    void groups() {
        for (const auto& [inner, outer] : m_board.groupParents) if (m_groups.count(inner)) m_groups[outer].push_back("group" + std::to_string(inner));
        for (const auto& [group, members] : m_groups) {
            const std::string own = kicad::uuid("group" + std::to_string(group));
            m_file << "  (group \"\"" << (m_out.version >= 8 ? " (uuid \"" + own + "\")" : " (id " + own + ")") << " (members";
            for (const std::string& member : members) m_file << (m_out.version >= 8 ? " \"" + kicad::uuid(member) + "\"" : " " + kicad::uuid(member));
            m_file << "))\n";
        }
    }

    const Board& m_board;
    Out& m_out;
    const std::map<std::string, kicad::Placed>& m_parts;
    const std::set<std::string>& m_everywhere;
    std::ostringstream m_file;
    std::string m_roleText;   // the reference or the value being written
    std::map<int, std::vector<std::string>> m_groups;
    Coord m_x = 0, m_y = 0;

public:
    bool m_poured = false;
};

std::string projectFile(const Board& board, Out& out, const std::set<std::string>& everywhere) {
    const Rules& rules = board.rules;
    const auto millimetres = [](Coord value) { return std::round(toMm(value) * 1e6) / 1e6; };
    json j;
    j["meta"] = {{"filename", out.project + ".kicad_pro"}, {"version", 1}};
    json& settings = j["board"]["design_settings"];
    settings["meta"] = {{"version", 2}};
    settings["defaults"] = {{"board_outline_line_width", 0.1}, {"copper_line_width", 0.2}, {"silk_line_width", 0.12}, {"silk_text_size_h", 1.0}, {"silk_text_size_v", 1.0}, {"silk_text_thickness", 0.15}, {"zones", {{"min_clearance", millimetres(rules.clearance)}}}};
    settings["rules"] = {{"min_clearance", 0.0}, {"min_track_width", millimetres(rules.minTrackWidth)}, {"min_via_diameter", millimetres(rules.minViaDiameter)}, {"min_via_annular_width", millimetres(rules.minAnnularRing)},
                         {"min_through_hole_diameter", millimetres(std::min(rules.minHole, rules.minViaDrill))}, {"min_hole_to_hole", millimetres(rules.holeToHole)}, {"min_hole_clearance", millimetres(rules.holeClearance)}, {"min_copper_edge_clearance", millimetres(rules.edgeClearance)},
                         {"min_silk_clearance", millimetres(rules.silkClearance)}, {"min_text_height", millimetres(rules.minTextHeight)}, {"min_text_thickness", millimetres(rules.minTextPen)}, {"min_connection", millimetres(rules.minConnection)},
                         {"min_resolved_spokes", rules.minSpokes}, {"min_microvia_diameter", millimetres(rules.microViaDiameter > 0 ? rules.microViaDiameter : fromMm(0.2))}, {"min_microvia_drill", millimetres(rules.microViaDrill > 0 ? rules.microViaDrill : fromMm(0.1))},
                         {"allow_blind_buried_vias", true}, {"allow_microvias", rules.microViaDiameter > 0}, {"solder_mask_to_copper_clearance", millimetres(rules.maskToCopper)}, {"use_height_for_length_calcs", true}};
    const auto netClass = [&](const std::string& name, Coord clearance, Coord width, Coord via, Coord drill, Coord pairWidth, Coord pairGap) {
        return json{{"name", name}, {"clearance", millimetres(clearance)}, {"track_width", millimetres(width)}, {"via_diameter", millimetres(via)}, {"via_drill", millimetres(drill)}, {"diff_pair_width", millimetres(pairWidth)}, {"diff_pair_gap", millimetres(pairGap)}, {"diff_pair_via_gap", 0.25},
                    {"microvia_diameter", 0.3}, {"microvia_drill", 0.1}, {"wire_width", 6}, {"bus_width", 12}, {"line_style", 0}, {"pcb_color", "rgba(0, 0, 0, 0.000)"}, {"schematic_color", "rgba(0, 0, 0, 0.000)"}};
    };
    const auto or_ = [](Coord own, Coord usual) { return own > 0 ? own : usual; };
    const Coord pairWidth = or_(rules.pairWidth, rules.trackWidth), pairGap = or_(rules.pairGap, rules.clearance);
    json classes = json::array({netClass("Default", rules.clearance, rules.trackWidth, rules.viaDiameter, rules.viaDrill, pairWidth, pairGap)}), patterns = json::array();
    int priority = 0;
    for (const NetClass& one : rules.classes) {
        json entry = netClass(one.name, or_(one.clearance, rules.clearance), or_(one.trackWidth, rules.trackWidth), or_(one.viaDiameter, rules.viaDiameter), or_(one.viaDrill, rules.viaDrill), or_(one.pairWidth, or_(one.trackWidth, pairWidth)), or_(one.pairGap, pairGap));
        if (out.version >= 9) entry["priority"] = priority++;
        if (out.version < 7) {
            // KiCad 6 names each net.
            entry["nets"] = json::array();
            for (std::size_t i = 1; i < board.nets.size(); ++i) if (board.classOf(static_cast<int>(i)) == &one) entry["nets"].push_back(kicad::netName(board, board.nets[i].name, everywhere));
        }
        classes.push_back(entry);
        for (const std::string& pattern : one.patterns) {
            patterns.push_back({{"netclass", one.name}, {"pattern", pattern}});
            // A net name of a sheet has a stroke before it there.
            if (!pattern.empty() && pattern[0] != '*' && pattern[0] != '/') patterns.push_back({{"netclass", one.name}, {"pattern", "/" + pattern}});
        }
    }
    j["net_settings"] = {{"classes", classes}, {"meta", {{"version", out.version >= 9 ? 4 : out.version >= 7 ? 3 : 2}}}};
    if (out.version >= 7) j["net_settings"]["netclass_patterns"] = patterns;
    // How heavy each finding is. Where KiCad has one check for several of ours, the heaviest counts.
    const auto weights = [&](const auto& table, json& into) {
        for (const auto& [theirs, ours] : table) {
            const auto own = rules.severity.find(ours);
            if (own == rules.severity.end()) continue;
            const auto rank = [](const std::string& word) { return word == "error" ? 2 : word == "warning" ? 1 : 0; };
            const std::string word = own->second == Severity::Error ? "error" : own->second == Severity::Warning ? "warning" : "ignore";
            if (!into.contains(theirs) || rank(into[theirs].template get<std::string>()) < rank(word)) into[theirs] = word;
        }
    };
    settings["rule_severities"] = json::object();
    weights(kicad::kBoardChecks, settings["rule_severities"]);
    json& erc = j["erc"];
    erc["meta"] = {{"version", 0}};
    erc["erc_exclusions"] = json::array();
    erc["rule_severities"] = json::object();
    weights(kicad::kSchematicChecks, erc["rule_severities"]);
    if (!rules.pinPairs.empty()) {
        json table = json::array();
        for (const auto& row : kicad::kPinPairs) table.push_back(row);
        for (const auto& [i, a] : kicad::kPinTypes) for (const auto& [k, b] : kicad::kPinTypes) {
            std::pair<std::string, std::string> both{pinTypeName(a), pinTypeName(b)};
            if (both.second < both.first) std::swap(both.first, both.second);
            const auto own = rules.pinPairs.find(both);
            if (own != rules.pinPairs.end()) table[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] = own->second == Severity::Error ? 2 : own->second == Severity::Warning ? 1 : 0;
        }
        erc["pin_map"] = table;
    }
    if (!rules.partClasses.empty() || rules.sheetsAreClasses) {
        if (out.version >= 9) {
            json assignments = json::array();
            for (const PartClass& one : rules.partClasses) {
                json conditions = json::object();
                const auto condition = [&](const char* key, const std::string& text) { if (!text.empty()) conditions[key] = {{"primary", text}, {"secondary", ""}}; };
                condition("REFERENCE", one.references), condition("FOOTPRINT", one.footprint);
                condition("SIDE", one.side == "front" ? "Front" : one.side == "back" ? "Back" : ""), condition("ROTATION", one.rotation), condition("SHEET_NAME", one.sheet), condition("CUSTOM", one.condition);
                if (const std::size_t is = one.field.find('='); is != std::string::npos) conditions["FOOTPRINT_FIELD"] = {{"primary", one.field.substr(0, is)}, {"secondary", one.field.substr(is + 1)}};
                assignments.push_back({{"component_class", one.name}, {"conditions_operator", "ALL"}, {"conditions", conditions}});
            }
            j["component_class_settings"] = {{"assignments", assignments}, {"meta", {{"version", 0}}}, {"sheet_component_classes", {{"enabled", rules.sheetsAreClasses}}}};
        } else {
            out.note("Classes of parts need KiCad 9 and were left out.");
        }
    }
    if (!rules.excluded.empty()) out.note("Findings of the checks set aside here are reported again there.");
    if (std::any_of(rules.classes.begin(), rules.classes.end(), [](const NetClass& one) { return one.impedance > 0 || one.diffImpedance > 0; })) out.note("The impedances asked of net classes are not in these files; the widths and gaps are.");
    if (!rules.netChains.empty()) out.note("Net chains need KiCad 10 and were left out.");
    if (!rules.tuningProfiles.empty()) out.note("Tuning profiles need KiCad 10 and were left out.");
    j["pcbnew"] = {{"page_layout_descr_file", ""}};
    j["schematic"] = {{"meta", {{"version", 1}}}, {"drawing", {{"default_line_thickness", 6.0}, {"default_text_size", 50.0}}}};
    j["sheets"] = json::array();
    j["text_variables"] = json::object();
    return j.dump(2) + "\n";
}

// Rules with conditions, clearances of pairs of nets, areas with rules of their own.
std::string rulesFile(const Board& board, Out& out, const std::set<std::string>& everywhere) {
    std::ostringstream made;
    const std::string& own = board.rules.customRules;
    if (own.find("(version") == std::string::npos) made << "(version 1)\n";
    if (!own.empty()) made << own << (own.back() == '\n' ? "" : "\n");
    const auto text = [](const std::string& of) {   // inside a condition
        std::string safe;
        for (char c : of) if (c != '\'' && c != '"') safe += c;
        return safe;
    };
    const auto side = [&](const char* item, const std::string& pattern) {
        if (pattern.empty() || pattern == "*") return std::string();
        if (pattern[0] == '@') return std::string(item) + ".NetClass == '" + text(pattern.substr(1)) + "'";
        // A net of a sheet has a stroke before its name there, one known everywhere has none.
        const std::string is = std::string(item) + ".NetName == '";
        return pattern[0] == '*' || pattern[0] == '/' ? is + text(pattern) + "'" : "(" + is + text(pattern) + "' || " + is + "/" + text(pattern) + "')";
    };
    if (own.find("NetName") != std::string::npos) out.note("Rules with conditions came along as they are written: a net named by a label on a sheet has a stroke before its name in KiCad.");
    int count = 0;
    // The first that fits counts here, the last there.
    for (std::size_t i = board.rules.pairClearances.size(); i-- > 0;) {
        const PairClearance& pair = board.rules.pairClearances[i];
        const std::string a = side("A", pair.a), b = side("B", pair.b);
        made << "(rule \"clearance " << i + 1 << "\"";
        if (!a.empty() || !b.empty()) made << " (condition \"" << a << (a.empty() || b.empty() ? "" : " && ") << b << "\")";
        if (!pair.layer.empty()) made << " (layer " << (pair.layer == "outer" || pair.layer == "inner" ? pair.layer : kicad::quoted(pair.layer)) << ")";
        made << " (constraint clearance (min " << mm(pair.clearance) << "mm)))\n", ++count;
    }
    for (std::size_t i = 0; i < board.ruleAreas.size(); ++i) {
        const RuleArea& area = board.ruleAreas[i];
        const std::string name = area.name.empty() ? "area " + std::to_string(i + 1) : area.name;
        std::string limits;
        if (area.clearance > 0) limits += " (constraint clearance (min " + mm(area.clearance) + "mm))";
        if (area.minTrackWidth > 0 || area.trackWidth > 0) limits += " (constraint track_width" + (area.minTrackWidth > 0 ? " (min " + mm(area.minTrackWidth) + "mm)" : std::string()) + (area.trackWidth > 0 ? " (opt " + mm(area.trackWidth) + "mm)" : std::string()) + ")";
        if (area.viaDiameter > 0) limits += " (constraint via_diameter (opt " + mm(area.viaDiameter) + "mm))";
        if (area.viaDrill > 0) limits += " (constraint hole_size (opt " + mm(area.viaDrill) + "mm))";
        if (limits.empty()) continue;
        std::string safe;
        for (char c : name) if (c != '"') safe += c;
        made << "(rule \"" << safe << "\" (condition \"A.insideArea('" << text(name) << "')\")" << limits << ")\n", ++count;
    }
    const Rules& rules = board.rules;
    const auto rule = [&](const std::string& name, const std::string& condition, const std::string& limit) {
        made << "(rule \"" << name << "\"" << (condition.empty() ? "" : " (condition \"" + condition + "\")") << " (constraint " << limit << "))\n", ++count;
    };
    if (rules.courtyardClearance > 0) rule("room between parts", {}, "courtyard_clearance (min " + mm(rules.courtyardClearance) + "mm)");
    if (rules.diffPairUncoupled > 0) rule("pairs side by side", "A.inDiffPair('*')", "diff_pair_uncoupled (max " + mm(rules.diffPairUncoupled) + "mm)");
    for (const Board::LengthGroup& group : board.lengthGroups) {
        if (group.byDelay || group.throughParts || std::any_of(group.nets.begin(), group.nets.end(), [](const std::string& net) { return net.find('>') != std::string::npos; })) {
            out.note("Groups of equal length that go through parts or are measured by time need KiCad 10 and were left out.");
            continue;
        }
        std::string nets;
        for (std::size_t i = 1; i < board.nets.size(); ++i) {
            if (std::none_of(group.nets.begin(), group.nets.end(), [&](const std::string& pattern) { return matchesPattern(board.nets[i].name, pattern); })) continue;
            nets += (nets.empty() ? "" : " || ") + std::string("A.NetName == '") + text(kicad::netName(board, board.nets[i].name, everywhere)) + "'";
        }
        if (nets.empty()) continue;
        const Coord near = std::max<Coord>(0, group.tolerance);
        rule("length of " + text(group.name), nets, group.target > 0 ? "length (min " + mm(std::max<Coord>(0, group.target - near)) + "mm) (opt " + mm(group.target) + "mm) (max " + mm(group.target + near) + "mm)" : "skew (max " + mm(near) + "mm)");
    }
    return own.empty() && !count ? std::string() : made.str();
}

}  // namespace

const std::vector<int>& kicadVersions() {
    static const std::vector<int> versions{6, 7, 8, 9};
    return versions;
}

std::map<std::string, std::string> kicadProjectFiles(const Board& board, const std::string& name, int version, std::vector<std::string>* notes) {
    const auto& known = kicadVersions();
    if (std::find(known.begin(), known.end(), version) == known.end()) throw std::invalid_argument("Files for KiCad " + std::to_string(version) + " cannot be written");
    std::map<std::string, std::string> files;
    Out out{version, notes, {}, name};
    std::map<std::string, kicad::Placed> parts;
    kicad::writeSchematic(board, out, files, parts);
    const std::set<std::string> everywhere = kicad::namesEverywhere(board.schematic);
    BoardWriter writer(board, out, parts, everywhere);
    files[name + ".kicad_pcb"] = writer.write();
    if (writer.m_poured) out.note("Poured copper is written without its fill: pour it in KiCad with B.");
    files[name + ".kicad_pro"] = projectFile(board, out, everywhere);
    if (std::string rules = rulesFile(board, out, everywhere); !rules.empty()) files[name + ".kicad_dru"] = std::move(rules);
    return files;
}

namespace {
std::filesystem::path projectPath(const std::string& path) {
    std::filesystem::path file(path);
    if (file.extension() != ".kicad_pro") file += ".kicad_pro";
    return file;
}
std::vector<std::string> there(const std::map<std::string, std::string>& files, const std::filesystem::path& folder) {
    std::vector<std::string> names;
    std::error_code error;
    for (const auto& [name, text] : files) if (std::filesystem::exists(folder / std::filesystem::path(name), error)) names.push_back(name);
    return names;
}
}  // namespace

std::vector<std::string> kicadFilesThere(const Board& board, const std::string& path, int version) {
    const std::filesystem::path project = projectPath(path);
    return there(kicadProjectFiles(board, project.stem().string(), version), project.parent_path());
}

std::vector<std::string> writeKicadProject(const Board& board, const std::string& path, int version, bool replace, std::vector<std::string>* notes) {
    const std::filesystem::path project = projectPath(path), folder = project.parent_path();
    const std::map<std::string, std::string> files = kicadProjectFiles(board, project.stem().string(), version, notes);
    if (!replace) {
        std::string names;
        for (const std::string& name : there(files, folder)) names += (names.empty() ? "" : ", ") + name;
        if (!names.empty()) throw std::runtime_error("These files are there already: " + names);
    }
    if (!folder.empty()) std::filesystem::create_directories(folder);
    std::vector<std::string> written;
    for (const auto& [name, text] : files) {
        writeTextFile((folder / std::filesystem::path(name)).string(), text);
        written.push_back((folder / std::filesystem::path(name)).string());
    }
    return written;
}

}  // namespace ctrleda::io
