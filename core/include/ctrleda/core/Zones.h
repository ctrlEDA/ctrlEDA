#pragma once

#include <set>

#include "ctrleda/core/Board.h"
#include "ctrleda/core/Copper.h"

namespace ctrleda::core {

// Works out the copper of every zone again, the higher priority first, equal ones in the order the zones
// are in the board. The fill
//   - stays inside the zone outline and the board, away from the board edge
//     and from holes without copper by the edge clearance,
//   - keeps the clearance rule (or the zone's own, when larger) from copper of every other net on its
//     layer, zones poured before it included,
//   - is hatched when the zone asks for it,
//   - runs solid over pads, tracks and vias of its own net,
//   - has no piece that is not joined to a pad, track or via of its net,
//     unless `keepLoosePieces` is set (the autorouter uses that to see where
//     copper could be before it joins pads to it).
// `layers`: only the pours on these; what is poured on the others stays as it is.
void fillZones(Board& board, bool keepLoosePieces = false, const std::set<int>* layers = nullptr);

// Removes the fill of every zone; the zones themselves stay.
void clearZoneFills(Board& board);

// The copper of a poured zone as areas: each an outline with its holes (an island inside a hole is an area
// of its own). Empty where the zone has no worked-out outlines (Zone::filled); then its strokes are all.
struct ZoneArea {
    std::vector<Point> outline;
    std::vector<std::vector<Point>> holes;
};
std::vector<ZoneArea> zoneAreas(const Zone& zone);

// The same copper as polygons without holes, for formats whose filled shapes cannot have them (Gerber
// regions): every area with holes is cut across through its holes until none is left. The pieces meet
// along their cuts exactly, and together cover what the areas cover. With `strip` the pieces are also cut
// into upright strips that wide, so that none has many corners (for the 3D view, which cuts them into
// triangles).
std::vector<std::vector<Point>> zoneSurfaces(const Zone& zone, Coord strip = 0);

// How a pour joins a pad of its net: as the zone says, or a rule with conditions (see CustomRules.h).
struct PadJoin {
    Zone::PadConnection how = Zone::PadConnection::Solid;
    Coord gap = 0, spoke = 0;
};
PadJoin padJoinOf(const Board& board, std::size_t zone, const CopperItem& pad);

// Whether a point is on the poured copper of a zone (by its outlines, `filled`).
bool onPour(const Zone& zone, Point at);

// The places where poured copper is narrower than `least` between two parts of it that are both wider.
struct Neck {
    Point at;
    double width = 0;
};
// `pads`: the middles of pads joined by thermal spokes; the spokes are not what is looked for.
std::vector<Neck> narrowPlaces(const Zone& zone, Coord least, const std::vector<Point>& pads = {});

// Where the tracks of these nets have no poured copper over or under them on `reference`: pieces that hang together are
// one place. `net`: a pattern of the nets whose pours count; empty = any.
struct BarePlace {
    Point at;
    int layer = 0;   // of the track
};
std::vector<BarePlace> withoutCopper(const Board& board, const std::vector<int>& nets, int reference, const std::string& net = {});

// Sharp points of the copper of a layer, all of it put together: a tip of less than `degrees` whose two sides are more
// than `least` apart at their ends. The etching leaves such a tip loose, and it comes off. `items`: collectCopper(board, false).
struct Sliver {
    Point at;
    double degrees = 0;
};
std::vector<Sliver> copperSlivers(const Board& board, const std::vector<CopperItem>& items, int layer, double degrees = 20, Coord least = 80'000);

}  // namespace ctrleda::core
