#pragma once

#include <string>
#include <vector>

#include "ctrleda/core/Board.h"

namespace ctrleda::core {

// How long the copper of a net is: the sum of its tracks, in nanometres. Vias and poured
// copper do not count; teardrops neither. The ways inside the packages (Pad::dieLength) do, once a track is laid.
double netLength(const Board& board, int net);
// How long a signal takes along the copper of a net, in picoseconds: each track by the build of the board on its
// layer (on an outer layer half in air, on an inner one wholly in the dielectric), and through its vias as deep as
// the layers they join there. 1 ps is about 0.15 mm.
double netDelay(const Board& board, int net);
// The delay of one millimetre of track of this width on a copper layer, ps.
double delayPerMm(const Board& board, int layer, Coord width);

// The same on the tracks of a net: as the tuning profile of its class says, when it has one.
double delayPerMm(const Board& board, int net, int layer, Coord width);

// How a chain of nets (NetChain) runs. When both its ends are said and its copper joins them, the way from the one
// to the other, through the parts in series (as far as their pads are apart), and what branches off it; else the sum of
// its tracks and those parts.
struct ChainPath {
    enum class Status { Through, NoEnds, Open, Loop } status = Status::NoEnds;
    double length = 0;   // nm
    double delay = 0;    // ps
    struct Stub {
        Point at;        // where it leaves the way
        int layer = 0;
        double length = 0, delay = 0;
    };
    std::vector<Stub> stubs;
};
std::vector<int> chainNets(const Board& board, const NetChain& chain);
ChainPath chainPath(const Board& board, const NetChain& chain);
// Chains that could be made: signals that go on through a part in series and are in no chain yet, with the pads
// they run between when these are plain.
std::vector<NetChain> possibleChains(const Board& board);

// The nets a length group names, by their indices, in the order of the board's nets.
std::vector<int> lengthGroupNets(const Board& board, const Board::LengthGroup& group);

// The signals of a group: each the nets it runs through, one after the other. Usually one net; more with "A>B" or when
// the group goes through the parts in series.
std::vector<std::vector<int>> lengthGroupSignals(const Board& board, const Board::LengthGroup& group);
// The nets a signal of this net runs through: over parts of two pads (R, L, FB, C) whose other net is no supply (it is
// poured nowhere and has four pads at most). Begins with the net itself.
std::vector<int> signalThrough(const Board& board, int net);
// How long this net of the group should be, in nm, so that its signal fits; 0 when the group says nothing of it.
double lengthGroupTarget(const Board& board, const Board::LengthGroup& group, int net);

// How a length group stands: the length its nets are held to (its target, or its longest routed
// net) and each routed net with its length. Nets with no track yet are left out.
struct LengthGroupState {
    double reference = 0;  // nm, or ps of a group measured by delay; 0 when nothing of it is routed
    struct Net {
        int net = 0;
        double length = 0;           // of all nets of the signal, nm
        double delay = 0;            // ps
        std::vector<int> nets;       // of the signal; `net` is the first
        bool fits = true;  // within the tolerance of the reference
    };
    std::vector<Net> nets;
    int off = 0;  // how many do not fit
};
LengthGroupState lengthGroupState(const Board& board, const Board::LengthGroup& group);

// Two nets that carry one signal as a pair: USB_DP / USB_DM, CLK_P / CLK_N, RX+ / RX-.
struct DiffPair {
    std::string name;  // what the two names share: "USB_D", "CLK", "RX"
    int positive = 0;  // net indices
    int negative = 0;
};

// The pairs among the nets of the board, by their names: the same name ending in
// P and N, + and -, or DP and DM (with or without an underscore before it).
std::vector<DiffPair> findDiffPairs(const Board& board);

// How the two nets of a pair run together: where a track of one lies beside a track of the other
// (parallel, on the same layer, no further apart than three times `gap`). A track that leaves a pad
// of the pair is not counted: there the two come out of their pads as far apart as the part has them.
struct DiffPairCoupling {
    double coupled = 0;   // nm of the positive net that have the negative beside them
    double off = 0;       // nm of that where the gap is not `gap`, by more than a tenth of it (10 um at least)
    double worst = 0;     // the gap furthest from `gap` that was found, nm; 0 when none is off
    Point at;             // where the worst one is
};
DiffPairCoupling diffPairCoupling(const Board& board, const DiffPair& pair, Coord gap);

// How much of a differential pair does not run side by side: for each of its nets, the length of its
// tracks with no track of the other net beside them (parallel, on the same layer, at most `reach`
// apart copper to copper), pieces out of pads included; the larger of the two, and the middle of the
// longest such stretch.
struct DiffPairUncoupled {
    double length = 0;  // nm
    Point at;
};
DiffPairUncoupled diffPairUncoupled(const Board& board, const DiffPair& pair, Coord reach);

// The two tracks of a pair from the line between them: each goes `distance` to a side of `centre`,
// `left` on the left seen along it, and turns where the centre line turns, so the two stay side by
// side round every corner. Points of the centre line that repeat or lie on a straight run are left
// out. Throws std::invalid_argument when the line has fewer than two different points, turns back
// on itself, or has a piece too short for the inner track to get round its corners.
struct PairPaths {
    std::vector<Point> left, right;
};
PairPaths offsetPair(const std::vector<Point>& centre, Coord distance);
// Lays both tracks of a pair along a centre line on a layer: `gap` between their edges, each
// `width` wide, the positive one on the left seen along the line (or on the right). Returns how
// many tracks were added. Throws as offsetPair, and for a gap or width that is not positive.
int routePairAlong(Board& board, const DiffPair& pair, const std::vector<Point>& centre, int layer, Coord gap, Coord width, bool positiveLeft = true);

}  // namespace ctrleda::core
