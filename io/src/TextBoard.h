#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Geometry.h"
#include "ctrleda/core/Zones.h"
#include "ctrleda/io/KicadImport.h"
#include "IntoBoard.h"
#include "Rings.h"

namespace ctrleda::io {

// Text of a program that writes in the code page of Windows for western Europe, as UTF-8; UTF-8 stays as it is.
inline std::string asUtf8(const std::string& text) {
    bool valid = true;
    for (std::size_t i = 0; i < text.size() && valid;) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const std::size_t length = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        valid = length > 0 && i + length <= text.size();
        for (std::size_t k = 1; k < length && valid; ++k) valid = (static_cast<unsigned char>(text[i + k]) & 0xC0) == 0x80;
        // Too long a spelling, half of a pair, beyond the last character.
        if (valid && length > 2) {
            const unsigned char d = static_cast<unsigned char>(text[i + 1]);
            valid = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d > 0x9F) && !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d > 0x8F);
        }
        i += std::max<std::size_t>(length, 1);
    }
    if (valid) return text;
    static const int special[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
    std::string made;
    made.reserve(text.size() + text.size() / 16);
    for (const char one : text) {
        const unsigned char c = static_cast<unsigned char>(one);
        const int code = c >= 0x80 && c < 0xA0 ? special[c - 0x80] : c;
        if (code < 0x80) made += static_cast<char>(code);
        else if (code < 0x800) made += static_cast<char>(0xC0 | (code >> 6)), made += static_cast<char>(0x80 | (code & 0x3F));
        else made += static_cast<char>(0xE0 | (code >> 12)), made += static_cast<char>(0x80 | ((code >> 6) & 0x3F)), made += static_cast<char>(0x80 | (code & 0x3F));
    }
    return made;
}

// What the readers of boards kept as text (PADS, gEDA pcb, P-CAD) have in common: the outline put together from its
// pieces, the origin moved to the corner of the board, and what is told about it all.
class TextBoard {
public:
    TextBoard(core::Board& made, KicadProjectReport* report) : board(made), m_report(report) { board.nets.resize(1); }

    core::Board& board;
    std::vector<std::pair<core::Point, core::Point>> edges;   // pieces of the outline and of the cut-outs
    std::vector<std::vector<core::Point>> closed;             // rings of it

    void note(const std::string& words) {
        if (m_report && m_said.insert(words).second) m_report->notes.push_back(words);
    }
    void edge(const std::vector<core::Point>& run) {
        for (std::size_t i = 1; i < run.size(); ++i) if (run[i - 1] != run[i]) edges.push_back({run[i - 1], run[i]});
    }
    static std::vector<core::Point> circle(core::Point centre, double radius, int corners = 72) {
        std::vector<core::Point> ring;
        for (int i = 0; i < corners; ++i) {
            const double angle = 2 * 3.14159265358979323846 * i / corners;
            ring.push_back({centre.x + static_cast<core::Coord>(std::llround(radius * std::cos(angle))), centre.y + static_cast<core::Coord>(std::llround(radius * std::sin(angle)))});
        }
        return ring;
    }
    // From `a` round `centre` by `sweep` degrees, the last point exactly `b` when it is given.
    static std::vector<core::Point> arc(core::Point a, core::Point centre, double sweep, const core::Point* b = nullptr) {
        const double x = static_cast<double>(a.x - centre.x), y = static_cast<double>(a.y - centre.y);
        const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(sweep) / 7.5)), 1, 720);
        std::vector<core::Point> run{a};
        for (int i = 1; i <= steps; ++i) {
            const double t = sweep * i / steps * 3.14159265358979323846 / 180;
            run.push_back({centre.x + static_cast<core::Coord>(std::llround(x * std::cos(t) - y * std::sin(t))), centre.y + static_cast<core::Coord>(std::llround(x * std::sin(t) + y * std::cos(t)))});
        }
        if (b) run.back() = *b;
        return run;
    }
    void track(int net, int layer, const std::vector<core::Point>& run, core::Coord width) {
        for (std::size_t i = 1; i < run.size(); ++i) {
            if (run[i - 1] == run[i] || width <= 0) continue;
            core::Track track;
            track.net = net, track.layer = layer, track.a = run[i - 1], track.b = run[i], track.width = width;
            board.tracks.push_back(track);
        }
    }

    // Copper drawn without saying whose it is belongs to the net of what it touches; where nothing it touches has a net,
    // they get one of their own together.
    void adopt() {
        using namespace core;
        struct Thing { Point at; int layer; int* net; Coord reach; bool pad; };
        std::vector<Thing> things;
        for (Footprint& part : board.footprints) {
            for (Pad& pad : part.pads) {
                if (pad.type == PadType::Mechanical) continue;
                const bool back = (part.side == Side::Back) != pad.opposite;
                things.push_back({footprintPoint(part, pad.offset), pad.type == PadType::Smd ? (back ? board.copperLayers - 1 : 0) : -1, &pad.net, std::min(pad.width, pad.height) / 2, true});
            }
        }
        for (Via& via : board.vias) things.push_back({via.position, -1, &via.net, via.diameter / 2, true});
        for (Track& t : board.tracks) if (t.net > 0) things.push_back({t.a, t.layer, &t.net, t.width / 2, false}), things.push_back({t.b, t.layer, &t.net, t.width / 2, false});
        int own = 0;
        const auto settle = [&](int& net, int layer, const auto& touches, bool poured = false) {
            std::map<int, int> votes;
            std::vector<int*> bare;
            for (const Thing& thing : things) {
                if ((thing.layer >= 0 && thing.layer != layer) || !touches(thing)) continue;
                if (*thing.net > 0) votes[*thing.net] += poured ? 0 : 1;
                else if (thing.pad) bare.push_back(thing.net);
            }
            if (poured) votes.clear();   // a pour keeps away from every net: only pads without one are its own
            if (!votes.empty()) net = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
            else if (!bare.empty()) net = board.addNet("copper " + std::to_string(++own));
            if (votes.size() < 2) for (int* one : bare) *one = net;
        };
        // An area that covers the pads of several nets would join them all: it cannot have been copper on the board.
        const auto joins = [&](const Zone& zone) {
            if (zone.net != 0 || !zone.solid || zone.outline.empty()) return false;
            std::set<int> nets;
            for (const Thing& thing : things) {
                if (thing.pad && *thing.net > 0 && (thing.layer < 0 || thing.layer == zone.layer) && insidePolygon({static_cast<double>(thing.at.x), static_cast<double>(thing.at.y)}, zone.outline)) nets.insert(*thing.net);
            }
            return nets.size() > 1;
        };
        const std::size_t before = board.zones.size();
        board.zones.erase(std::remove_if(board.zones.begin(), board.zones.end(), joins), board.zones.end());
        if (board.zones.size() != before) note("Filled areas without a net that cover pads of several nets were left out: they would join them.");
        for (Zone& zone : board.zones) {
            if (zone.net != 0 || zone.outline.empty()) continue;
            settle(zone.net, zone.layer, [&](const Thing& thing) {
                const double x = static_cast<double>(thing.at.x), y = static_cast<double>(thing.at.y), r = static_cast<double>(thing.reach);
                return insidePolygon({x, y}, zone.outline) || insidePolygon({x - r, y}, zone.outline) || insidePolygon({x + r, y}, zone.outline) || insidePolygon({x, y - r}, zone.outline) || insidePolygon({x, y + r}, zone.outline);
            }, !zone.solid);
        }
        for (std::size_t round = 0, left = 1; left > 0 && round < 50; ++round) {   // from piece to piece of a drawn line
            left = 0;
            std::map<std::tuple<int, Coord, Coord>, int> ends;
            for (const Track& t : board.tracks) if (t.net > 0) ends[{t.layer, t.a.x, t.a.y}] = t.net, ends[{t.layer, t.b.x, t.b.y}] = t.net;
            for (Track& t : board.tracks) {
                if (t.net != 0) continue;
                for (Point p : {t.a, t.b}) if (const auto found = ends.find({t.layer, p.x, p.y}); found != ends.end()) t.net = found->second;
                if (t.net == 0 && round == 0) {
                    settle(t.net, t.layer, [&](const Thing& thing) {
                        const Coord reach = thing.reach + t.width / 2;
                        return std::hypot(static_cast<double>(thing.at.x - t.a.x), static_cast<double>(thing.at.y - t.a.y)) < static_cast<double>(reach) ||
                               std::hypot(static_cast<double>(thing.at.x - t.b.x), static_cast<double>(thing.at.y - t.b.y)) < static_cast<double>(reach);
                    });
                }
                if (t.net != 0) ++left;
            }
        }
    }

    // The largest ring is the board, those inside it cut-outs. The lower left corner becomes the origin.
    void finish() {
        using namespace core;
        if (!edges.empty() && !ringsOf(edges, 20'000, closed)) note("A part of the board outline is not a closed line and was left out.");
        const auto area = [](const std::vector<Point>& ring) {
            double sum = 0;
            for (std::size_t i = 0; i < ring.size(); ++i) {
                const Point p = ring[i], q = ring[(i + 1) % ring.size()];
                sum += static_cast<double>(p.x) * static_cast<double>(q.y) - static_cast<double>(q.x) * static_cast<double>(p.y);
            }
            return std::abs(sum) / 2;
        };
        std::sort(closed.begin(), closed.end(), [&](const auto& a, const auto& b) { return area(a) > area(b); });
        if (closed.empty()) {
            note("The file has no outline of the board: a rectangle round everything stands in for it.");
            bool any = false;
            Point low, high;
            const auto take = [&](Point p) {
                if (!any) low = high = p, any = true;
                low = {std::min(low.x, p.x), std::min(low.y, p.y)}, high = {std::max(high.x, p.x), std::max(high.y, p.y)};
            };
            for (const Footprint& part : board.footprints) for (const Pad& pad : part.pads) take(footprintPoint(part, pad.offset));
            for (const Track& t : board.tracks) take(t.a), take(t.b);
            for (const Via& via : board.vias) take(via.position);
            for (const Zone& zone : board.zones) for (Point p : zone.outline) take(p);
            const Coord edge = fromMm(2);
            if (any) closed.push_back({{low.x - edge, low.y - edge}, {high.x + edge, low.y - edge}, {high.x + edge, high.y + edge}, {low.x - edge, high.y + edge}});
        }
        board.outline = closed.empty() ? std::vector<Point>{} : closed.front();
        board.cutouts.assign(closed.size() > 1 ? closed.begin() + 1 : closed.end(), closed.end());
        Point low;
        if (!board.outline.empty()) {
            low = board.outline.front();
            for (Point p : board.outline) low = {std::min(low.x, p.x), std::min(low.y, p.y)};
        }
        const auto shift = [&](Point& p) { p = {p.x - low.x, p.y - low.y}; };
        for (Point& p : board.outline) shift(p);
        for (auto& cut : board.cutouts) for (Point& p : cut) shift(p);
        for (Footprint& part : board.footprints) shift(part.position);
        for (Track& t : board.tracks) shift(t.a), shift(t.b);
        for (Via& via : board.vias) shift(via.position);
        for (Zone& zone : board.zones) for (Point& p : zone.outline) shift(p);
        for (Keepout& keepout : board.keepouts) for (Point& p : keepout.outline) shift(p);
        for (FootprintGraphic& graphic : board.drawings) {
            shift(graphic.a);
            if (graphic.kind == FootprintGraphic::Kind::Line || graphic.kind == FootprintGraphic::Kind::Arc) shift(graphic.b);
            for (Point& p : graphic.points) shift(p);
        }
        if (m_report) {
            m_report->footprints += static_cast<int>(board.footprints.size());
            m_report->tracks += static_cast<int>(board.tracks.size());
            m_report->vias += static_cast<int>(board.vias.size());
            m_report->zones += static_cast<int>(board.zones.size());
        }
        fillZones(board);
    }

    // What the rules of the board ask at least: no more than what is on it.
    void limits() {
        core::Rules& r = board.rules;
        for (const core::Track& track : board.tracks) if (!track.drawing) r.minTrackWidth = std::min(r.minTrackWidth, track.width);
        std::map<std::pair<core::Coord, core::Coord>, int> usualVia;
        for (const core::Via& one : board.vias) {
            r.minViaDrill = std::min(r.minViaDrill, one.drill), r.minViaDiameter = std::min(r.minViaDiameter, one.diameter);
            r.minAnnularRing = std::min(r.minAnnularRing, (one.diameter - one.drill) / 2), r.minHole = std::min(r.minHole, one.drill);
            ++usualVia[{one.diameter, one.drill}];
        }
        if (!usualVia.empty()) {
            const auto most = std::max_element(usualVia.begin(), usualVia.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
            r.viaDiameter = most->first.first, r.viaDrill = most->first.second;
        }
    }

    // A pad stands in a pour of its net, and no line of its thermal relief comes to the copper there: Allegro turned them or
    // joined the pad whole, which the pour does not say in a place that is known. Such a pad is joined whole.
    void joinWhole() {
        using namespace core;
        if (std::none_of(board.zones.begin(), board.zones.end(), [](const Zone& zone) { return !zone.solid; })) return;
        const Connectivity copper = findConnectivity(board);
        // Conductors with more of a pour than the ends of lines that come to nothing, which lie close round their pad.
        std::map<int, std::vector<std::size_t>> padsOf;
        for (std::size_t i = 0; i < copper.items.size(); ++i) if (copper.items[i].kind == CopperItem::Kind::Pad && copper.items[i].net > 0) padsOf[copper.group[i]].push_back(i);
        std::set<int> poured;
        for (std::size_t i = 0; i < copper.items.size(); ++i) {
            const CopperItem& item = copper.items[i];
            if (item.kind != CopperItem::Kind::Zone || poured.count(copper.group[i])) continue;
            const Vec2 low = item.shape.min(), high = item.shape.max();
            const double round = static_cast<double>(board.zones[static_cast<std::size_t>(item.index)].thermalGap) + 0.2e6;
            const std::vector<std::size_t>& pads = padsOf[copper.group[i]];
            const bool end = std::any_of(pads.begin(), pads.end(), [&](std::size_t p) {
                const Vec2 from = copper.items[p].shape.min(), to = copper.items[p].shape.max();
                return low.x >= from.x - round && low.y >= from.y - round && high.x <= to.x + round && high.y <= to.y + round;
            });
            if (!end) poured.insert(copper.group[i]);
        }
        std::map<std::pair<int, int>, std::vector<const Zone*>> pours;   // by net and layer
        for (const Zone& zone : board.zones) if (!zone.solid) pours[{zone.net, zone.layer}].push_back(&zone);
        for (std::size_t i = 0; i < copper.items.size(); ++i) {
            const CopperItem& item = copper.items[i];
            if (item.kind != CopperItem::Kind::Pad || item.wall || item.more || item.net <= 0 || poured.count(copper.group[i])) continue;
            Footprint& part = board.footprints[static_cast<std::size_t>(item.index)];
            Pad& pad = part.pads[static_cast<std::size_t>(item.padIndex)];
            const Vec2 centre = toVec(padPosition(part, pad));
            for (int layer = 0; layer < board.copperLayers && !pad.pour; ++layer) {
                const auto here = pours.find({item.net, layer});
                if (here == pours.end() || !item.onLayer(layer)) continue;
                for (const Zone* zone : here->second) if (insidePolygon(centre, zone->outline)) { pad.pour = PadConnection::Solid; break; }
            }
        }
    }

private:
    KicadProjectReport* m_report;
    std::set<std::string> m_said;
};

}  // namespace ctrleda::io
