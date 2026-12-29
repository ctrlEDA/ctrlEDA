#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::core {

// One piece of copper on the board, with its exact outline. Design rule
// checks, connectivity and the router all work on this list, so they agree
// on what the copper looks like.
struct CopperItem {
    enum class Kind { Pad, Track, Via, Zone };
    Kind kind = Kind::Pad;
    int net = 0;
    int layer = 0;  // -1 = every copper layer, or those from firstLayer to lastLayer
    int firstLayer = 0, lastLayer = -1;  // with layer -1: lastLayer -1 = every layer (a blind or buried via says which)
    Shape shape;
    int index = 0;     // footprint, track, via or zone index in the board
    int padIndex = 0;  // pad index in the footprint, or stroke index in the zone fill
    // With layer -1: layers (a bit for each) on which this copper is not. A pad or via whose unused inner layers are
    // bare is two items: its pad without those layers, and the wall of its hole on them alone.
    std::uint64_t without = 0;
    bool wall = false;
    // The same pad or via on the layers where it has another shape (Pad::forms, Via::sizes). It follows the item it belongs to.
    bool more = false;

    bool onLayer(int other) const {
        if (other < 0) return true;
        if (layer >= 0) return layer == other;
        return (lastLayer < 0 || (other >= firstLayer && other <= lastLayer)) && (other > 63 || ((without >> other) & 1) == 0);
    }
    bool sharesLayer(const CopperItem& other) const {
        if (other.layer >= 0) return onLayer(other.layer);
        if (layer >= 0) return other.onLayer(layer);
        // Both on several layers: all of them, or two spans that meet.
        if (!(lastLayer < 0 || other.lastLayer < 0 || (firstLayer <= other.lastLayer && other.firstLayer <= lastLayer))) return false;
        return (without | other.without) == 0 || (layers() & other.layers()) != 0;
    }
    std::uint64_t layers() const {
        if (layer >= 0) return std::uint64_t{1} << std::min(layer, 63);
        const std::uint64_t upTo = lastLayer < 0 || lastLayer >= 63 ? ~std::uint64_t{0} : (std::uint64_t{1} << (lastLayer + 1)) - 1;
        return upTo & ~((std::uint64_t{1} << std::clamp(lastLayer < 0 ? 0 : firstLayer, 0, 63)) - 1) & ~without;
    }
};

// Which inner layers of pads and vias with Pad::innerWhereUsed have no copper of theirs: nothing of their net comes to
// them there. A bit for each layer; 0 for every other pad and via.
class BareLayers {
public:
    explicit BareLayers(const Board& board);
    // With other tracks and vias on it than its own; they must outlive this.
    BareLayers(const Board& board, const std::vector<Track>& tracks, const std::vector<Via>& vias);
    std::uint64_t of(const Footprint& footprint, const Pad& pad) const;
    std::uint64_t of(const Via& via) const;
    // Whether the pad or the via has its copper on that layer (which it goes through).
    template <typename... Thing>
    bool pad(int layer, const Thing&... thing) const { return layer < 0 || layer > 63 || ((of(thing...) >> layer) & 1) == 0; }

private:
    std::uint64_t at(Point centre, Coord reach, int net, int first, int last) const;
    const Board& m_board;
    std::map<std::pair<int, int>, std::vector<const Track*>> m_tracks;   // by net and layer
    std::map<std::pair<int, int>, std::vector<const Zone*>> m_pours;
};

Shape padShape(const Footprint& footprint, const Pad& pad);
// Its shape on one copper layer (Pad::forms).
Shape padShape(const Board& board, const Footprint& footprint, const Pad& pad, int layer);

// Without `pours`: without the strokes of the poured copper, which are most of it on a large board.
std::vector<CopperItem> collectCopper(const Board& board, bool pours = true);
// The same piece by piece, added to `items`: of the pads, of tracks and of vias, those of the board or others tried
// on it (which decide what of the pads is bare, see BareLayers).
void addPadCopper(std::vector<CopperItem>& items, const Board& board, const BareLayers& bare);
void addTrackCopper(std::vector<CopperItem>& items, const std::vector<Track>& tracks);
void addViaCopper(std::vector<CopperItem>& items, const Board& board, const std::vector<Via>& vias, const BareLayers& bare);

// Holes without copper (mounting holes), as circles. Copper keeps the edge
// clearance from them.
std::vector<Shape> mechanicalHoles(const Board& board);

// The clearance a pad asks for itself (Pad::clearance); of two pads the wider of the two counts. Empty: neither does.
std::optional<Coord> ownClearance(const Board& board, const CopperItem& a);
std::optional<Coord> ownClearance(const Board& board, const CopperItem& a, const CopperItem& b);

// "pad R1.2", "track 14", "via 3".
std::string describe(const Board& board, const CopperItem& item);

// Which pieces of copper are joined into one conductor.
// Pads with a plated hole and vias keep copper on the inner layers only where they need it, or (on = false) everywhere.
// How many changed.
int setInnerWhereUsed(Board& board, bool pads, bool vias, bool on);

struct Connectivity {
    std::vector<CopperItem> items;
    std::vector<int> group;  // group[i] = id of the conductor items[i] belongs to
};

Connectivity findConnectivity(const Board& board);
// The same, joined only for the copper of one net: the pieces of other nets are each their own group.
// The groups of that net are the very ones findConnectivity gives.
Connectivity findConnectivity(const Board& board, int onlyNet);

// A missing connection: two pads of the same net that are not joined yet.
struct Airwire {
    int net = 0;
    int fromFootprint = 0, fromPad = 0;
    int toFootprint = 0, toPad = 0;
    Point from;
    Point to;
};

// The shortest set of connections that would complete every net.
std::vector<Airwire> findAirwires(const Board& board);

}  // namespace ctrleda::core
