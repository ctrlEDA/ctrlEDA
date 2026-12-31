#include "ctrleda/route/Router.h"
#include "ctrleda/route/Fanout.h"
#include "ctrleda/route/PairRoute.h"
#include "ctrleda/core/Length.h"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <future>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <queue>
#include <set>
#include <stdexcept>
#include <thread>
#include <unordered_map>

#include "ctrleda/core/Copper.h"
#include "ctrleda/core/Zones.h"

namespace ctrleda::route {
namespace {

using core::Board;
using core::Coord;
using core::CopperItem;
using core::Point;
using core::Shape;
using core::Vec2;

// What may be on a grid cell.
constexpr std::uint8_t kFree = 0;
constexpr std::uint8_t kSoft = 1;  // blocked by a track or via this run made: it can be taken out
constexpr std::uint8_t kHard = 2;  // blocked by a pad, the board edge or the user's own copper

constexpr float kSoftPenalty = 40.0f;  // cost of pushing through a cell another routed net uses
constexpr float kAcross = 2.0f;   // a step across the direction a layer is for
constexpr float kAslant = 1.25f;  // a diagonal step on such a layer
constexpr float kPourLayerCost = 2.5f;  // a track on a layer with another net's pour costs this much more
constexpr float kHistoryStep = 3.0f;   // added to a cell each time nets fight over it
constexpr float kHistoryMax = 30.0f;
constexpr float kFought = 0.3f;   // how much dearer overlapping gets on a cell with each point of its history
constexpr float kNegotiateGrowth = 1.4f;  // the price of overlapping another net grows so much each round
constexpr int kNegotiatePatience = 8;   // rounds without fewer nets overlapping before it ends
constexpr float kNegotiateMax = 2000.0f;
constexpr float kReservePenalty = 6.0f;  // a step through the way out of another net's pad between close neighbours
constexpr double kReserveLength = 0.8e6;  // that way out reaches this far from the end of the pad, nm
constexpr int kImproveTries = 8;   // improve: tries for each open net without fewer open before it ends
constexpr int kImproveMost = 80;   // and so many at most
constexpr int kTogether = 4;       // tries that start from one board
constexpr float kTurn45 = 0.3f;
constexpr float kTurn90 = 1.0f;
constexpr std::size_t kPoursKept = 3;   // pours of each layer kept (Router::pour)
constexpr double kSlack = 2.0;
constexpr int kBlock = 4;              // cells across a block of the survey (Router::surveyFrom)
constexpr float kSurveySlack = 4.0f;   // steps the survey may be off by
constexpr float kSurveyFrom = 40;      // steps to go from which a survey is worth its while
constexpr double kWindowMargin = 8e6;   // routeNet: room around the pads of a net in its first try, nm  // nanometres kept beyond every rule, against rounding

const int kDx[8] = {1, 1, 0, -1, -1, -1, 0, 1};
const int kDy[8] = {0, 1, 1, 1, 0, -1, -1, -1};

// A place where new copper may join a conductor: a pad, the end of a track, a via.
struct Attach {
    Point point;
    int layer = -1;  // -1 = every layer from firstLayer to lastLayer
    int firstLayer = 0, lastLayer = 1 << 20;   // a blind or buried via reaches only its own layers
    bool isPad = false;
    Shape pad;
    std::string name;
};

// One conductor of a net: copper that is already joined together.
struct Island {
    std::vector<int> members;  // indices into the copper list
    std::vector<Attach> points;
    bool hasPad = false;
    bool hasZone = false;
};

// A grid node a search may start from or end at.
struct Seed {
    int node = 0;
    int attach = -1;  // index into the attach list, -1 = the node is already on a routed track
    float cost = 0;   // length of the short track from the attach point to the node, in cells
    bool neck = false;  // that short track is laid at the narrowest width the board allows
};

class Router {
public:
    // `keepPours`: the poured copper stays as it is (straightening, which does not route).
    Router(Board& board, const Options& options, bool keepPours = false) : m_board(board), m_options(options), m_holes(core::mechanicalHoles(board)) {
        m_grid = options.grid;
        if (m_grid < core::fromMm(0.01)) {
            throw std::runtime_error("The routing grid must be at least 0.01 mm");
        }
        m_layers = board.copperLayers;
        // The blind and buried vias of the rules that are not through vias, first layer before last.
        if (options.blindVias) {
            for (auto [from, to] : board.rules.viaSpans) {
                if (from > to) std::swap(from, to);
                if (from < 0 || to >= m_layers || from == to || (from == 0 && to == m_layers - 1)) continue;
                if (std::find(m_spans.begin(), m_spans.end(), std::pair{from, to}) == m_spans.end()) m_spans.push_back({from, to});
            }
        }
        m_madeTrack.assign(board.tracks.size(), 0);
        m_madeVia.assign(board.vias.size(), 0);
        for (const core::Zone& zone : board.zones) {
            m_zoneNets.insert(zone.net);
        }
        // Poured copper gives way to tracks: it is taken out while the signal
        // nets are routed and poured again around them afterwards.
        if (!keepPours) core::clearZoneFills(board);
        setExtent();
        m_history.assign(static_cast<std::size_t>(m_cells) * m_layers, 0.0f);
        reserveWaysOut();
    }

    // Which tracks and vias of the board were laid by a run and may be taken out again. A later run on the same board
    // is told what an earlier one laid.
    std::pair<std::vector<char>, std::vector<char>> made() const { return {m_madeTrack, m_madeVia}; }
    void setMade(std::pair<std::vector<char>, std::vector<char>> made) { m_madeTrack = std::move(made.first), m_madeVia = std::move(made.second); }

    // `more`: an earlier run left some connections open; they are looked for in the board as it is, and only what stands in
    // their way is taken out.
    Result run(bool more = false) {
        m_more = more;
        const auto started = std::chrono::steady_clock::now();
        Result result;

        std::vector<int> nets = m_options.nets;
        if (nets.empty()) {
            for (int net = 1; net < static_cast<int>(m_board.nets.size()); ++net) {
                nets.push_back(net);
            }
        }
        // Short nets first: they have the fewest ways around an obstacle.
        std::map<int, double> span = netSpans();
        std::erase_if(nets, [&](int net) { return !span.count(net); });
        std::stable_sort(nets.begin(), nets.end(), [&](int a, int b) { return span[a] < span[b]; });

        // Nets with poured copper are joined to their pour after the signal nets.
        std::vector<int> signals;
        for (int net : nets) {
            if (!m_zoneNets.count(net)) {
                signals.push_back(net);
            }
        }

        // Power pins first: every pad of a net with a pour gets its short track
        // and via into the pour while there is still room next to it.
        if (!m_zoneNets.empty()) {
            for (int net : m_zoneNets) {
                // Stop is felt here too: on a large board this takes a good while.
                if (!progressSays(0, static_cast<int>(signals.size()))) break;
                pour(true);
                std::string ignored;
                joinPadsToPour(net, ignored);
            }
            unpour();
        }

        for (const core::Airwire& wire : core::findAirwires(m_board)) ++m_connections[wire.net];
        const int budget = m_options.maxRipups >= 0 ? m_options.maxRipups
                                                    : std::max(50, 10 * static_cast<int>(signals.size()));
        m_budget = budget;
        std::deque<int> queue(signals.begin(), signals.end());
        std::map<int, std::string> failed;
        m_total = static_cast<int>(signals.size());
        if (more) {
            for (int net : signals) failed[net] = "no free path was found";
            queue.clear();
            routePartly(failed);
        } else if (m_options.negotiateRounds > 0) {
            // The nets that still overlap after the rounds go to the queue, taken out, the rest stays.
            queue = negotiate(signals, failed, result);
        }
        routeQueue(queue, failed, result);
        if (m_stopped) result.stopped = true;

        // Nets that failed get one more try: the board may have changed since.
        for (auto it = failed.begin(); it != failed.end() && !result.stopped && !more;) {
            std::string reason;
            if (routeNet(it->first, false, reason)) {
                it = failed.erase(it);
            } else {
                ++it;
            }
        }

        if (!result.stopped && !more) {
            optimize(signals, failed);
        }
        routeZoneNets(failed, result);
        if (!result.stopped) routePartly(failed);
        if (!result.stopped) improve(failed, result);
        if (!result.stopped && !m_touched.empty()) {
            // The nets laid around others in that are pulled once more, unless a pour is cut by it.
            const int open = sumOf(openPoured());
            unpour();
            const std::vector<core::Track> tracks = m_board.tracks;
            const std::vector<core::Via> vias = m_board.vias;
            const auto madeBefore = made();
            optimize({m_touched.begin(), m_touched.end()}, failed);
            if (sumOf(openPoured()) > open) {
                m_board.tracks = tracks, m_board.vias = vias;
                setMade(madeBefore);
            }
            unpour();
        }
        for (int net : m_touched) {
            if (std::find(signals.begin(), signals.end(), net) == signals.end()) signals.push_back(net);
        }
        if (!result.stopped && !m_board.zones.empty()) pour(false);
        // Straightened last, when nothing is routed any more: straight tracks would take room the
        // pours still need. Poured copper is poured again around them; should that leave a pad of a
        // pour cut off, the tracks stay as they were.
        if (!result.stopped && m_options.smooth) {
            const auto openByNet = [&] {
                std::map<int, int> count;
                for (const core::Airwire& wire : core::findAirwires(m_board)) ++count[wire.net];
                return count;
            };
            const std::map<int, int> before = openByNet();
            const std::vector<core::Track> tracks = m_board.tracks;
            const std::vector<core::Via> vias = m_board.vias;
            const std::vector<char> made = m_madeTrack;
            if (smooth(signals, failed)) {
                // A net that has more open connections than before (its pour was cut off) gets its tracks back.
                // Settled only when the copper is poured around the tracks as they are in the end, and a net that got its
                // old tracks back does not run into one that was laid where they had been.
                const std::vector<char> madeVias = m_madeVia;
                bool settled = false;
                for (int round = 0; round < 12; ++round) {
                    if (!m_board.zones.empty()) pour(false);
                    std::set<int> worse;
                    for (const auto& [net, count] : openByNet()) {
                        const auto was = before.find(net);
                        if (count > (was == before.end() ? 0 : was->second)) worse.insert(net);
                    }
                    if (worse.empty()) {
                        settled = true;
                        break;
                    }
                    for (std::size_t t = m_board.tracks.size(); t-- > 0;) {
                        if (worse.count(m_board.tracks[t].net)) {
                            m_board.tracks.erase(m_board.tracks.begin() + static_cast<std::ptrdiff_t>(t));
                            m_madeTrack.erase(m_madeTrack.begin() + static_cast<std::ptrdiff_t>(t));
                        }
                    }
                    for (std::size_t t = 0; t < tracks.size(); ++t) {
                        if (worse.count(tracks[t].net)) {
                            m_board.tracks.push_back(tracks[t]);
                            m_madeTrack.push_back(made[t]);
                        }
                    }
                    for (std::size_t v = 0; v < vias.size(); ++v) {
                        if (worse.count(vias[v].net)) m_board.vias[v] = vias[v];
                    }
                    if (std::any_of(worse.begin(), worse.end(), [&](int net) { return meetsOthers(net); })) break;
                }
                if (!settled) {
                    m_board.tracks = tracks;
                    m_board.vias = vias;
                    m_madeTrack = made;
                    m_madeVia = madeVias;
                    if (!m_board.zones.empty()) pour(false);
                }
            }
        }

        std::set<int> open;
        for (const core::Airwire& wire : core::findAirwires(m_board)) {
            open.insert(wire.net);
        }
        for (int net : nets) {
            NetResult entry;
            entry.net = net;
            entry.routed = !open.count(net);
            for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
                if (m_madeTrack[t] && m_board.tracks[t].net == net) {
                    const Vec2 a = core::toVec(m_board.tracks[t].a);
                    const Vec2 b = core::toVec(m_board.tracks[t].b);
                    entry.lengthMm += std::hypot(a.x - b.x, a.y - b.y) / 1e6;
                }
            }
            for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
                entry.vias += m_madeVia[v] && m_board.vias[v].net == net;
            }
            if (!entry.routed) {
                const auto walled = m_walledIn.find(net);
                entry.reason = failed.count(net) ? failed[net] : walled != m_walledIn.end() ? walled->second.reason : "no free path was found";
                entry.walledIn = walled != m_walledIn.end();
                ++result.failed;
            } else {
                ++result.routed;
            }
            result.nets.push_back(entry);
        }
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        return result;
    }

private:
    std::map<int, std::size_t> m_connections;   // how many each net wants
    int m_total = 0;  // nets in the queue at the start, for the progress call
    int m_lastDone = 0, m_lastAll = 0;   // what the progress call was last told
    bool m_stopped = false;              // the progress call asked to stop

    // Asks through the progress call with what it was told last; once asked to stop, stays stopped.
    bool stopAsked() {
        if (!m_stopped && m_options.progress && !m_options.progress(m_lastDone, m_lastAll)) m_stopped = true;
        return m_stopped;
    }
    bool progressSays(int done, int all) {
        m_lastDone = done;
        m_lastAll = all;
        if (m_stopped) return false;
        if (m_options.progress && !m_options.progress(done, all)) m_stopped = true;
        return !m_stopped;
    }

    // Whether a track or via the run laid for a net comes too close to other copper (poured copper gives way).
    bool meetsOthers(int net) {
        islandsOf(net);
        for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
            const core::Track& track = m_board.tracks[t];
            if (m_madeTrack[t] && track.net == net && !stubClear(net, track.layer, core::toVec(track.a), core::toVec(track.b), false, track.width)) return true;
        }
        for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
            const core::Via& via = m_board.vias[v];
            if (!m_madeVia[v] || via.net != net) continue;
            for (int layer = core::viaFirstLayer(m_board, via); layer <= core::viaLastLayer(m_board, via); ++layer) {
                if (!stubClear(net, layer, core::toVec(via.position), core::toVec(via.position), false, std::max(core::viaDiameterOn(m_board, via, layer), via.drill))) return true;
            }
        }
        return false;
    }

    // Routes the nets in the queue. A net that finds no way is routed through
    // other nets' tracks; those nets are taken out and queued again.
    void routeQueue(std::deque<int>& queue, std::map<int, std::string>& failed, Result& result) {
        // Taking nets out goes up and down: the board with the fewest connections open is kept for the end.
        struct Best {
            std::size_t open = std::numeric_limits<std::size_t>::max();
            std::vector<core::Track> tracks;
            std::vector<core::Via> vias;
            std::vector<char> madeTrack, madeVia;
            std::set<int> nets;
        } best;
        int bestAt = result.ripups;
        const int patience = std::max(100, 2 * m_total);   // nets taken out without a better board before it is given up
        const auto openNow = [&] {
            std::set<int> open(queue.begin(), queue.end());
            for (const auto& [net, reason] : failed) open.insert(net);
            return open;
        };
        const auto keepBest = [&](bool last) {
            const std::set<int> open = openNow();
            std::size_t missing = 0;
            for (int net : open) missing += m_connections[net];
            if (missing < best.open) {
                bestAt = result.ripups;
                if (!last) best = {missing, m_board.tracks, m_board.vias, m_madeTrack, m_madeVia, open};
                return;
            }
            if (!last || missing <= best.open) return;
            m_board.tracks = best.tracks, m_board.vias = best.vias, m_madeTrack = best.madeTrack, m_madeVia = best.madeVia;
            for (int net : best.nets) if (!failed.count(net)) failed[net] = "no free path was found";
            std::erase_if(failed, [&](const auto& entry) { return !best.nets.count(entry.first); });
        };
        while (!queue.empty()) {
            keepBest(false);
            if (!progressSays(std::max(0, m_total - static_cast<int>(queue.size())), m_total)) {
                result.stopped = true;
                for (int left : queue) failed[left] = "routing was stopped";
                queue.clear();
                break;
            }
            const int net = queue.front();
            queue.pop_front();
            std::string reason;
            // While nets may still be taken out, a free way that is a long detour is not looked for:
            // going through other nets and routing them again is usually shorter for both, and
            // searching the whole board for a way that is not there was most of the router's time.
            const bool mayTakeOut = result.ripups < m_budget && result.ripups - bestAt < patience;
            m_boundDetours = mayTakeOut;
            const bool free = routeNet(net, false, reason);
            m_boundDetours = false;
            if (free) {
                failed.erase(net);
                continue;
            }
            if (mayTakeOut) {
                std::string softReason;
                if (forceNet(net, softReason)) {
                    std::size_t firstTrack = m_board.tracks.size(), firstVia = m_board.vias.size();   // what was laid is last
                    while (firstTrack > 0 && m_board.tracks[firstTrack - 1].net == net) --firstTrack;
                    while (firstVia > 0 && m_board.vias[firstVia - 1].net == net) --firstVia;
                    for (int victim : victimsOf(net, firstTrack, firstVia)) {
                        removeMade(victim);
                        ++result.ripups;
                        if (std::find(queue.begin(), queue.end(), victim) == queue.end()) {
                            queue.push_back(victim);
                        }
                    }
                    failed.erase(net);
                    continue;
                }
                reason = softReason;
            }
            failed[net] = reason;
        }
        keepBest(true);
    }

    // A net that found no way for all of it gets the connections there is room for.
    void routePartly(std::map<int, std::string>& failed) {
        for (auto& [net, reason] : failed) {
            if (m_stopped) return;
            if (!m_zoneNets.count(net)) routeNet(net, false, reason, true);
        }
    }

    // A pad between neighbours too close for a track to pass (the pins of a fine-pitch QFP or SOIC) can only
    // be left along its length, out from the part or in under it. The cells of those two ways, as far as
    // kReserveLength from its ends, are kept for its net: other nets may cross them, at a price, so that they
    // do not run along the row of pads and wall the pins in. Where two pads' ways overlap, neither is kept.
    void reserveWaysOut() {
        const double needed = 2 * static_cast<double>(m_board.rules.clearance) + static_cast<double>(m_board.rules.minTrackWidth);
        std::map<int, std::vector<const CopperItem*>> byPart;
        const std::vector<CopperItem> copper = core::collectCopper(m_board);
        for (const CopperItem& item : copper) {
            if (item.kind == CopperItem::Kind::Pad && item.net > 0 && item.layer >= 0) byPart[item.index].push_back(&item);
        }
        std::vector<int> owner(static_cast<std::size_t>(m_cells) * m_layers, 0);
        bool any = false;
        const double g = static_cast<double>(m_grid);
        for (const auto& [part, pads] : byPart) {
            if (pads.size() < 8) continue;
            for (const CopperItem* pad : pads) {
                const Vec2 lo = pad->shape.min(), hi = pad->shape.max();
                const double w = hi.x - lo.x, h = hi.y - lo.y;
                const bool alongX = w > h;
                if (std::max(w, h) < 1.8 * std::min(w, h)) continue;  // not a long pad
                // The nearest pad beside it, across its length.
                double gap = 1e300;
                for (const CopperItem* other : pads) {
                    if (other == pad || other->layer != pad->layer) continue;
                    const Vec2 olo = other->shape.min(), ohi = other->shape.max();
                    const bool overlapAlong = alongX ? (olo.x < hi.x && ohi.x > lo.x) : (olo.y < hi.y && ohi.y > lo.y);
                    if (!overlapAlong) continue;
                    gap = std::min(gap, alongX ? std::max(olo.y - hi.y, lo.y - ohi.y) : std::max(olo.x - hi.x, lo.x - ohi.x));
                }
                if (gap >= needed) continue;
                any = true;
                const double r = kReserveLength;
                const std::array<std::array<double, 4>, 2> ways = alongX
                    ? std::array<std::array<double, 4>, 2>{{{hi.x, lo.y, hi.x + r, hi.y}, {lo.x - r, lo.y, lo.x, hi.y}}}
                    : std::array<std::array<double, 4>, 2>{{{lo.x, hi.y, hi.x, hi.y + r}, {lo.x, lo.y - r, hi.x, lo.y}}};
                for (const auto& way : ways) {
                    const int x0 = std::max(0, static_cast<int>(std::ceil((way[0] - static_cast<double>(m_originX)) / g)));
                    const int x1 = std::min(m_width - 1, static_cast<int>(std::floor((way[2] - static_cast<double>(m_originX)) / g)));
                    const int y0 = std::max(0, static_cast<int>(std::ceil((way[1] - static_cast<double>(m_originY)) / g)));
                    const int y1 = std::min(m_height - 1, static_cast<int>(std::floor((way[3] - static_cast<double>(m_originY)) / g)));
                    for (int y = y0; y <= y1; ++y) {
                        for (int x = x0; x <= x1; ++x) {
                            int& at = owner[static_cast<std::size_t>(pad->layer) * m_cells + y * m_width + x];
                            at = at == 0 || at == pad->net ? pad->net : -1;
                        }
                    }
                }
            }
        }
        if (any) m_reserve = std::move(owner);
    }

    // Negotiated congestion (Options::negotiateRounds). Returns the nets to route one by one afterwards:
    // those that still overlap another net (their copper taken out) and those that found no way at all.
    std::deque<int> negotiate(const std::vector<int>& signals, std::map<int, std::string>& failed, Result& result, float start = 1.0f) {
        std::vector<int> todo = signals;
        std::set<int> overlapping;
        m_softPenalty = start;
        std::size_t fewest = std::numeric_limits<std::size_t>::max();
        struct {
            std::vector<core::Track> tracks;
            std::vector<core::Via> vias;
            std::vector<char> madeTrack, madeVia;
            std::set<int> overlapping;
            std::map<int, std::string> failed;
        } best;   // the round with the fewest nets overlapping
        int since = 0;
        for (int round = 0; round < m_options.negotiateRounds && !todo.empty() && !result.stopped; ++round) {
            for (std::size_t done = 0; done < todo.size(); ++done) {
                const int net = todo[done];
                if (!progressSays(static_cast<int>(done), static_cast<int>(todo.size()))) {
                    result.stopped = true;
                    break;
                }
                removeMade(net);
                std::string reason;
                // The way that costs least, overlaps counted at their price; a net that has none even so
                // waits for the queue.
                if (!forceNet(net, reason)) {
                    failed[net] = reason;
                } else {
                    failed.erase(net);
                }
            }
            overlapping = overlappingNets();
            if (overlapping.empty()) break;
            // Some nets there is no room for: more rounds would only move the same ones to and fro.
            if (overlapping.size() < fewest) fewest = overlapping.size(), since = 0, best = {m_board.tracks, m_board.vias, m_madeTrack, m_madeVia, overlapping, failed};
            else if (++since >= kNegotiatePatience) break;
            todo.assign(overlapping.begin(), overlapping.end());
            // Routed again in the order of the first round: short nets first.
            std::sort(todo.begin(), todo.end(), [&](int a, int b) {
                return std::find(signals.begin(), signals.end(), a) < std::find(signals.begin(), signals.end(), b);
            });
            m_softPenalty = std::min(kNegotiateMax, m_softPenalty * kNegotiateGrowth);
        }
        m_softPenalty = kSoftPenalty;
        if (overlapping.size() > fewest) {
            m_board.tracks = best.tracks, m_board.vias = best.vias, m_madeTrack = best.madeTrack, m_madeVia = best.madeVia;
            overlapping = best.overlapping, failed = best.failed;
        }
        std::deque<int> queue;
        if (!overlapping.empty()) {
            // As few as do it: the one in the way of the most others for its connections first, until none lies over another.
            std::map<int, std::set<int>> with;
            for (const auto& [a, b] : overlaps(true)) with[a].insert(b), with[b].insert(a);
            while (!with.empty()) {
                const auto worth = [&](const auto& entry) { return static_cast<double>(entry.second.size()) / static_cast<double>(std::max<std::size_t>(1, m_connections[entry.first])); };
                const int net = std::max_element(with.begin(), with.end(), [&](const auto& a, const auto& b) { return worth(a) < worth(b); })->first;
                for (int other : with[net]) {
                    with[other].erase(net);
                    if (with[other].empty()) with.erase(other);
                }
                with.erase(net);
                removeMade(net);
                queue.push_back(net);
            }
            overlapping = {queue.begin(), queue.end()};
        }
        for (const auto& [net, reason] : failed) {
            if (!overlapping.count(net)) queue.push_back(net);
        }
        return queue;
    }

    // ---- pads no track gets out of ------------------------------------------

    // Pads of a net with no way to the others even through everything this run laid: the pads, the edge and the
    // user's own copper around them leave no room. The net is routed without them, so that one such pad does not
    // cost the whole net.
    struct WalledIn {
        std::set<std::array<Coord, 3>> pads;   // where they are, and the layer
        std::vector<std::string> names;        // the first few of them
        int count = 0;
        std::string reason;
    };
    std::map<int, WalledIn> m_walledIn;
    std::optional<std::array<Coord, 3>> m_onlyPad;   // routeNet joins this pad to the pour and leaves the others
    bool m_holdPours = false;      // forceNet leaves those alone: they were just laid
    bool m_throughPours = false;   // the short tracks and vias into the pours count as soft too

    static std::array<Coord, 3> keyOf(const Attach& attach) { return {attach.point.x, attach.point.y, static_cast<Coord>(attach.layer)}; }
    bool isWalledIn(int net, const Island& island) const {
        const auto found = m_walledIn.find(net);
        return found != m_walledIn.end() && std::any_of(island.points.begin(), island.points.end(), [&](const Attach& attach) { return attach.isPad && found->second.pads.count(keyOf(attach)); });
    }

    // Finds them for a net that has no copper of this run. False when there are none (that are not known yet).
    bool findWalledIn(int net) {
        std::vector<Island> islands = islandsOf(net);
        std::erase_if(islands, [&](const Island& island) { return !island.hasPad || isWalledIn(net, island); });
        if (islands.size() < 2) return false;
        m_winX1 = -1;
        buildGrids(net);
        m_attach.clear();
        // What is reached from the pads of an island, over all layers; an island that starts on what another reached is
        // of one group with it.
        std::vector<int> reached(static_cast<std::size_t>(m_cells) * m_layers, -1), group(islands.size()), size(islands.size(), 0), stack;
        std::iota(group.begin(), group.end(), 0);
        const auto rootOf = [&](int i) {
            while (group[static_cast<std::size_t>(i)] != i) i = group[static_cast<std::size_t>(i)];
            return i;
        };
        for (int i = 0; i < static_cast<int>(islands.size()); ++i) {
            for (const Seed& seed : seedsOfIsland(net, islands[static_cast<std::size_t>(i)], true)) {
                if (reached[seed.node] < 0) reached[seed.node] = i, stack.push_back(seed.node);
                else group[static_cast<std::size_t>(rootOf(reached[seed.node]))] = rootOf(i);
            }
            while (!stack.empty()) {
                const int node = stack.back();
                stack.pop_back();
                ++size[static_cast<std::size_t>(i)];
                around(node, kSoft, [&](int next) {
                    if (reached[next] >= 0) return;
                    reached[next] = i;
                    stack.push_back(next);
                });
            }
        }
        // The group with the most pads is routed, of two alike the one with more room around it.
        std::map<int, std::pair<int, int>> groups;
        for (int i = 0; i < static_cast<int>(islands.size()); ++i) {
            auto& [members, room] = groups[rootOf(i)];
            ++members, room += size[static_cast<std::size_t>(i)];
        }
        if (groups.size() < 2) return false;
        const int kept = std::max_element(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
        WalledIn& walled = m_walledIn[net];
        for (int i = 0; i < static_cast<int>(islands.size()); ++i) {
            if (rootOf(i) == kept) continue;
            for (const Attach& attach : islands[static_cast<std::size_t>(i)].points) {
                if (!attach.isPad || !walled.pads.insert(keyOf(attach)).second) continue;
                if (walled.names.size() < 6) walled.names.push_back(attach.name);
                ++walled.count;
            }
        }
        std::string names;
        for (const std::string& name : walled.names) names += (names.empty() ? "" : ", ") + name;
        if (walled.count > static_cast<int>(walled.names.size())) names += ", ...";
        walled.reason = "no way out of " + names + " for a " + widthText(net) + " track past the copper around";
        return true;
    }

    // Routes a net through the tracks of others when it must, then through the short tracks into the pours as well
    // (they are taken away and joined again later), and in the end without the pads that are walled in.
    bool forceNet(int net, std::string& reason) {
        while (true) {
            if (routeNet(net, true, reason)) return true;
            if (m_stopped) return false;
            const bool pours = !m_zoneNets.empty() && !m_zoneNets.count(net) && !m_holdPours;
            if (pours) {
                const std::size_t firstTrack = m_board.tracks.size(), firstVia = m_board.vias.size();
                m_throughPours = true;
                const bool done = routeNet(net, true, reason);
                if (done) clearStubs(net, firstTrack, firstVia);
                m_throughPours = false;
                if (done) return true;
            }
            m_throughPours = !m_zoneNets.count(net);
            const bool found = findWalledIn(net);
            m_throughPours = false;
            if (!found) return false;
        }
    }

    // Takes the short tracks and vias into the pours away that the copper just added for `net` runs into.
    void clearStubs(int net, std::size_t firstTrack, std::size_t firstVia) {
        const std::vector<CopperItem> copper = core::collectCopper(m_board);
        std::vector<char> tracks(m_board.tracks.size(), 0), vias(m_board.vias.size(), 0);
        const auto fresh = [&](const CopperItem& item) {
            return item.net == net && ((item.kind == CopperItem::Kind::Track && item.index >= static_cast<int>(firstTrack)) || (item.kind == CopperItem::Kind::Via && item.index >= static_cast<int>(firstVia)));
        };
        for (const CopperItem& item : copper) {
            if (!isMade(item) || item.net == net || !m_zoneNets.count(item.net)) continue;
            if (std::none_of(copper.begin(), copper.end(), [&](const CopperItem& other) {
                    return fresh(other) && other.sharesLayer(item) && core::distance(other.shape, item.shape) < static_cast<double>(gapTo(net, item, item.layer)) + kSlack;
                })) continue;
            (item.kind == CopperItem::Kind::Track ? tracks : vias)[static_cast<std::size_t>(item.index)] = 1;
        }
        // The rest of a short track goes with its piece.
        for (bool more = true; more;) {
            more = false;
            for (std::size_t t = 0; t < tracks.size(); ++t) {
                const core::Track& track = m_board.tracks[t];
                if (!tracks[t]) continue;
                const auto meets = [&](Point p) { return p == track.a || p == track.b; };
                for (std::size_t k = 0; k < tracks.size(); ++k) {
                    if (!tracks[k] && m_madeTrack[k] && m_board.tracks[k].net == track.net && (meets(m_board.tracks[k].a) || meets(m_board.tracks[k].b))) tracks[k] = 1, more = true;
                }
                for (std::size_t v = 0; v < vias.size(); ++v) {
                    if (!vias[v] && m_madeVia[v] && m_board.vias[v].net == track.net && meets(m_board.vias[v].position)) vias[v] = 1;
                }
            }
        }
        for (std::size_t t = tracks.size(); t-- > 0;) {
            if (tracks[t]) m_board.tracks.erase(m_board.tracks.begin() + static_cast<std::ptrdiff_t>(t)), m_madeTrack.erase(m_madeTrack.begin() + static_cast<std::ptrdiff_t>(t));
        }
        for (std::size_t v = vias.size(); v-- > 0;) {
            if (vias[v]) m_board.vias.erase(m_board.vias.begin() + static_cast<std::ptrdiff_t>(v)), m_madeVia.erase(m_madeVia.begin() + static_cast<std::ptrdiff_t>(v));
        }
    }

    // Nets of this run whose copper lies closer to another net's than the rules allow.
    std::set<int> overlappingNets() const {
        std::set<int> out;
        for (const auto& [a, b] : overlaps(false)) out.insert(a), out.insert(b);
        return out;
    }
    // Which nets lie over which; `all` = every pair, not only as many as name each such net once.
    std::set<std::pair<int, int>> overlaps(bool all) const {
        const std::vector<CopperItem> copper = core::collectCopper(m_board);
        std::vector<const CopperItem*> made;
        for (const CopperItem& item : copper) {
            if (isSoft(item)) made.push_back(&item);
        }
        // Pieces by the 1 mm squares they reach into, with the widest gap of the rules around them.
        const Coord widest = m_board.widestClearance();
        const double square = 1e6, reach = static_cast<double>(widest);
        std::unordered_map<long long, std::vector<std::size_t>> squares;
        const auto key = [](long long x, long long y) { return (x << 32) ^ (y & 0xffffffffLL); };
        for (std::size_t i = 0; i < made.size(); ++i) {
            const Vec2 lo = made[i]->shape.min(), hi = made[i]->shape.max();
            for (long long y = static_cast<long long>(std::floor((lo.y - reach) / square)); y <= static_cast<long long>(std::floor((hi.y + reach) / square)); ++y) {
                for (long long x = static_cast<long long>(std::floor((lo.x - reach) / square)); x <= static_cast<long long>(std::floor((hi.x + reach) / square)); ++x) {
                    squares[key(x, y)].push_back(i);
                }
            }
        }
        std::set<int> out;
        std::set<std::pair<int, int>> pairs;
        std::set<std::pair<std::size_t, std::size_t>> checked;
        for (const auto& [where, items] : squares) {
            for (std::size_t a = 0; a < items.size(); ++a) {
                for (std::size_t b = a + 1; b < items.size(); ++b) {
                    const CopperItem& one = *made[items[a]];
                    const CopperItem& two = *made[items[b]];
                    if (one.net == two.net || (all ? pairs.count(std::minmax(one.net, two.net)) > 0 : out.count(one.net) && out.count(two.net)) || !one.sharesLayer(two)) continue;
                    if (!checked.insert({std::min(items[a], items[b]), std::max(items[a], items[b])}).second) continue;
                    if (core::distance(one.shape, two.shape) < static_cast<double>(gapTo(one.net, two, two.layer)) - kSlack) {
                        out.insert(one.net);
                        out.insert(two.net);
                        pairs.insert(std::minmax(one.net, two.net));
                    }
                }
            }
        }
        return pairs;
    }

    // ---- grid ------------------------------------------------------------

    void setExtent() {
        double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
        const auto include = [&](Vec2 lo, Vec2 hi) {
            minX = std::min(minX, lo.x);
            minY = std::min(minY, lo.y);
            maxX = std::max(maxX, hi.x);
            maxY = std::max(maxY, hi.y);
        };
        if (m_board.outline.size() >= 3) {
            for (Point p : m_board.outline) {
                include(core::toVec(p), core::toVec(p));
            }
        } else {
            for (const CopperItem& item : core::collectCopper(m_board)) {
                include(item.shape.min(), item.shape.max());
            }
            const double margin = 5e6;  // room to route around the parts of a board without an outline
            minX -= margin;
            minY -= margin;
            maxX += margin;
            maxY += margin;
        }
        if (minX > maxX) {
            minX = minY = 0;
            maxX = maxY = 0;
        }
        const double g = static_cast<double>(m_grid);
        m_originX = static_cast<Coord>(std::floor(minX / g)) * m_grid;
        m_originY = static_cast<Coord>(std::floor(minY / g)) * m_grid;
        m_width = static_cast<int>(std::floor((maxX - static_cast<double>(m_originX)) / g)) + 1;
        m_height = static_cast<int>(std::floor((maxY - static_cast<double>(m_originY)) / g)) + 1;
        if (static_cast<double>(m_width) * m_height * m_layers > 60e6) {
            throw std::runtime_error("The board is too large for a " + std::to_string(core::toMm(m_grid)) +
                                     " mm routing grid; use a coarser grid");
        }
        m_cells = m_width * m_height;

        // Cells inside the outline, row by row.
        m_inside.assign(m_cells, m_board.outline.size() >= 3 ? 0 : 1);
        if (m_board.outline.size() >= 3) {
            const std::size_t count = m_board.outline.size();
            for (int y = 0; y < m_height; ++y) {
                const double py = cellY(y);
                std::vector<double> crossings;
                for (std::size_t i = 0; i < count; ++i) {
                    const Vec2 a = core::toVec(m_board.outline[i]);
                    const Vec2 b = core::toVec(m_board.outline[(i + 1) % count]);
                    if ((a.y > py) != (b.y > py)) {
                        crossings.push_back(a.x + (b.x - a.x) * (py - a.y) / (b.y - a.y));
                    }
                }
                std::sort(crossings.begin(), crossings.end());
                for (std::size_t c = 0; c + 1 < crossings.size(); c += 2) {
                    const int from = std::max(0, static_cast<int>(std::ceil((crossings[c] - static_cast<double>(m_originX)) / g)));
                    const int to = std::min(m_width - 1, static_cast<int>(std::floor((crossings[c + 1] - static_cast<double>(m_originX)) / g)));
                    for (int x = from; x <= to; ++x) {
                        m_inside[y * m_width + x] = 1;
                    }
                }
            }
        }
        findAreaCells();
    }

    double cellX(int x) const { return static_cast<double>(m_originX + static_cast<Coord>(x) * m_grid); }
    double cellY(int y) const { return static_cast<double>(m_originY + static_cast<Coord>(y) * m_grid); }
    Point cellPoint(int cell) const {
        return {m_originX + static_cast<Coord>(cell % m_width) * m_grid,
                m_originY + static_cast<Coord>(cell / m_width) * m_grid};
    }

    bool isMade(const CopperItem& item) const {
        if (item.kind == CopperItem::Kind::Track) {
            return item.index < static_cast<int>(m_madeTrack.size()) && m_madeTrack[item.index];
        }
        if (item.kind == CopperItem::Kind::Via) {
            return item.index < static_cast<int>(m_madeVia.size()) && m_madeVia[item.index];
        }
        return false;
    }

    // Copper this run made may be taken out again to let another net through.
    // The copper of nets with a pour is the exception: their short tracks and
    // vias into the pour are placed first and stay.
    bool isSoft(const CopperItem& item) const { return isMade(item) && (m_throughPours || !m_zoneNets.count(item.net)); }

    // ---- areas with a track width or a via of their own ----------------------

    // Which width a cell takes on each layer: 0 = that of the net, 2i + 1 = inside area width i, 2i + 2 = along the
    // edge of such an area, where the track changes and the wider of the two is kept free. And which via.
    void findAreaCells() {
        for (const core::RuleArea& area : m_board.ruleAreas) {
            if (area.outline.size() < 3) continue;
            m_areaClearances = m_areaClearances || area.clearance > 0;
            if (area.trackWidth > 0 && m_areaWidths.size() < 100 && std::find(m_areaWidths.begin(), m_areaWidths.end(), area.trackWidth) == m_areaWidths.end()) m_areaWidths.push_back(area.trackWidth);
            const std::pair via{area.viaDiameter, area.viaDrill};
            if (area.viaDiameter > 0 && area.viaDrill > 0 && m_areaVias.size() < 200 && std::find(m_areaVias.begin(), m_areaVias.end(), via) == m_areaVias.end()) m_areaVias.push_back(via);
        }
        if (!m_areaVias.empty()) {
            m_viaClass.assign(static_cast<std::size_t>(m_cells), 0);
            for (int cell = 0; cell < m_cells; ++cell) {
                for (const core::RuleArea& area : m_board.ruleAreas) {
                    if (area.viaDiameter <= 0 || area.viaDrill <= 0 || area.outline.size() < 3 || !core::insidePolygon({cellX(cell % m_width), cellY(cell / m_width)}, area.outline)) continue;
                    m_viaClass[static_cast<std::size_t>(cell)] = static_cast<std::uint8_t>(1 + (std::find(m_areaVias.begin(), m_areaVias.end(), std::pair{area.viaDiameter, area.viaDrill}) - m_areaVias.begin()));
                    break;
                }
            }
            m_viaBoxes.assign(m_areaVias.size() + 1, {});
            for (int cell = 0; cell < m_cells; ++cell) m_viaBoxes[m_viaClass[static_cast<std::size_t>(cell)]].add(cell % m_width, cell / m_width);
        }
        if (m_areaWidths.empty()) return;
        m_widthClass.assign(static_cast<std::size_t>(m_cells) * m_layers, 0);
        m_widthBoxes.assign(static_cast<std::size_t>(m_layers) * (2 * m_areaWidths.size() + 1), {});
        std::vector<std::uint8_t> own(static_cast<std::size_t>(m_cells));
        for (int layer = 0; layer < m_layers; ++layer) {
            for (int cell = 0; cell < m_cells; ++cell) {
                own[static_cast<std::size_t>(cell)] = 0;
                for (const core::RuleArea& area : m_board.ruleAreas) {
                    if (area.trackWidth <= 0 || area.outline.size() < 3 || (area.layer >= 0 && area.layer != layer) || !core::insidePolygon({cellX(cell % m_width), cellY(cell / m_width)}, area.outline)) continue;
                    own[static_cast<std::size_t>(cell)] = static_cast<std::uint8_t>(1 + (std::find(m_areaWidths.begin(), m_areaWidths.end(), area.trackWidth) - m_areaWidths.begin()));
                    break;
                }
            }
            for (int y = 0; y < m_height; ++y) {
                for (int x = 0; x < m_width; ++x) {
                    const std::uint8_t mine = own[static_cast<std::size_t>(y * m_width + x)];
                    bool edge = false;
                    std::uint8_t widest = mine;
                    for (int ny = std::max(0, y - 1); ny <= std::min(m_height - 1, y + 1); ++ny) {
                        for (int nx = std::max(0, x - 1); nx <= std::min(m_width - 1, x + 1); ++nx) {
                            const std::uint8_t other = own[static_cast<std::size_t>(ny * m_width + nx)];
                            if (other == mine) continue;
                            edge = true;
                            if (other != 0 && (widest == 0 || m_areaWidths[other - 1u] > m_areaWidths[widest - 1u])) widest = other;
                        }
                    }
                    if (widest != 0) m_widthClass[static_cast<std::size_t>(layer) * m_cells + static_cast<std::size_t>(y * m_width + x)] = static_cast<std::uint8_t>(2 * (widest - 1) + (edge ? 2 : 1));
                }
            }
            for (int cell = 0; cell < m_cells; ++cell) {
                const std::size_t kind = m_widthClass[static_cast<std::size_t>(layer) * m_cells + static_cast<std::size_t>(cell)];
                m_widthBoxes[static_cast<std::size_t>(layer) * (2 * m_areaWidths.size() + 1) + kind].add(cell % m_width, cell / m_width);
            }
        }
    }

    // Whether a cell belongs to the width (or via) being marked just now.
    bool counts(int cell) const { return !m_only || m_only[cell] == m_onlyClass; }
    // The cells of each class lie in a box: what is nowhere near it need not be looked at.
    struct CellBox {
        int x0 = std::numeric_limits<int>::max(), y0 = std::numeric_limits<int>::max(), x1 = -1, y1 = -1;
        void add(int x, int y) { x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y); }
    };
    bool beside(const Shape& shape, double reach) const {
        if (!m_onlyBox) return false;
        const Vec2 low = shape.min(), high = shape.max();
        return m_onlyBox->x1 < 0 || cellX(m_onlyBox->x0) > high.x + reach || cellX(m_onlyBox->x1) < low.x - reach || cellY(m_onlyBox->y0) > high.y + reach || cellY(m_onlyBox->y1) < low.y - reach;
    }

    // Calls put(half) for every half width tracks have on a layer, the marks of each going only to its cells.
    template <typename Put>
    void perTrack(int layer, double half, Put put) {
        if (m_areaWidths.empty()) {
            put(half);
            return;
        }
        m_only = &m_widthClass[static_cast<std::size_t>(layer) * m_cells];
        m_onlyClass = 0;
        put(half);
        for (std::size_t i = 0; i < m_areaWidths.size(); ++i) {
            const double inside = static_cast<double>(m_areaWidths[i]) / 2;
            m_onlyClass = static_cast<std::uint8_t>(2 * i + 1);
            m_onlyBox = &m_widthBoxes[static_cast<std::size_t>(layer) * (2 * m_areaWidths.size() + 1) + m_onlyClass];
            put(inside);
            m_onlyClass = static_cast<std::uint8_t>(2 * i + 2);
            ++m_onlyBox;
            put(std::max(inside, half));
        }
        m_onlyBox = nullptr;
        m_only = nullptr;
    }
    // The same for vias: put(half its diameter, half its drill).
    template <typename Put>
    void perVia(int net, Put put) {
        const double half = static_cast<double>(m_board.viaDiameterOf(net)) / 2, drill = static_cast<double>(m_board.viaDrillOf(net)) / 2;
        if (m_areaVias.empty()) {
            put(half, drill);
            return;
        }
        m_only = m_viaClass.data();
        m_onlyClass = 0;
        put(half, drill);
        for (std::size_t i = 0; i < m_areaVias.size(); ++i) {
            m_onlyClass = static_cast<std::uint8_t>(i + 1);
            m_onlyBox = &m_viaBoxes[i + 1];
            put(static_cast<double>(m_areaVias[i].first) / 2, static_cast<double>(m_areaVias[i].second) / 2);
        }
        m_onlyBox = nullptr;
        m_only = nullptr;
    }

    // Raises every cell of `grid` whose centre is closer than `reach` to the shape.
    void mark(std::uint8_t* grid, const Shape& shape, double reach, std::uint8_t level) {
        if (beside(shape, reach)) return;
        const double g = static_cast<double>(m_grid);
        const int x0 = std::max(0, static_cast<int>(std::floor((shape.min().x - reach - static_cast<double>(m_originX)) / g)));
        const int x1 = std::min(m_width - 1, static_cast<int>(std::ceil((shape.max().x + reach - static_cast<double>(m_originX)) / g)));
        const int y0 = std::max(0, static_cast<int>(std::floor((shape.min().y - reach - static_cast<double>(m_originY)) / g)));
        const int y1 = std::min(m_height - 1, static_cast<int>(std::ceil((shape.max().y + reach - static_cast<double>(m_originY)) / g)));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                std::uint8_t& cell = grid[y * m_width + x];
                if (cell < level && counts(y * m_width + x) && core::distance({cellX(x), cellY(y)}, shape) < reach) {
                    cell = level;
                }
            }
        }
    }

    // The width of a new track of a net on a layer (Board::trackWidthOn), looked up once for each.
    core::Coord widthOn(int net, int layer) const {
        const auto found = m_widthOn.find({net, layer});
        if (found != m_widthOn.end()) return found->second;
        return m_widthOn[{net, layer}] = m_board.trackWidthOn(net, layer);
    }

    // The gap copper of `net` keeps from a piece of other copper. The clearance of every net is looked up
    // once: finding the class of a net by its name for every pair of pieces was a good part of the run.
    core::Coord gapTo(int net, const CopperItem& item, int layer) const {
        if (const std::optional<core::Coord> own = core::ownClearance(m_board, item)) return *own;
        if (m_areaClearances) return m_board.clearanceAround(net, item.net, item.shape, layer);
        if (!m_board.rules.pairClearances.empty() || !m_board.rules.ruledClearances.empty()) {
            const std::array<int, 3> key{std::min(net, item.net), std::max(net, item.net), layer};
            const auto found = m_pairGap.find(key);
            if (found != m_pairGap.end()) return found->second;
            return m_pairGap[key] = m_board.clearanceBetween(net, item.net, layer);
        }
        if (m_netClearance.size() != m_board.nets.size()) {
            m_netClearance.resize(m_board.nets.size());
            for (std::size_t i = 0; i < m_netClearance.size(); ++i) m_netClearance[i] = m_board.clearanceOf(static_cast<int>(i));
        }
        const auto of = [&](int which) {
            return which >= 0 && which < static_cast<int>(m_netClearance.size()) ? m_netClearance[static_cast<std::size_t>(which)] : m_board.clearanceOf(which);
        };
        return std::max(of(net), of(item.net));
    }

    // The cells mark() would raise for a pad and a reach, worked out once: the pads do not move while
    // the board is routed, and the grids are filled anew for every net.
    const std::vector<int>& padCells(std::size_t pad, const Shape& shape, double reach) {
        if (m_padCells.size() <= pad) m_padCells.resize(pad + 1);
        const auto found = m_padCells[pad].find(reach);
        if (found != m_padCells[pad].end()) return found->second;
        std::vector<int>& cells = m_padCells[pad][reach];
        const double g = static_cast<double>(m_grid);
        const int x0 = std::max(0, static_cast<int>(std::floor((shape.min().x - reach - static_cast<double>(m_originX)) / g)));
        const int x1 = std::min(m_width - 1, static_cast<int>(std::ceil((shape.max().x + reach - static_cast<double>(m_originX)) / g)));
        const int y0 = std::max(0, static_cast<int>(std::floor((shape.min().y - reach - static_cast<double>(m_originY)) / g)));
        const int y1 = std::min(m_height - 1, static_cast<int>(std::ceil((shape.max().y + reach - static_cast<double>(m_originY)) / g)));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                if (core::distance({cellX(x), cellY(y)}, shape) < reach) cells.push_back(y * m_width + x);
            }
        }
        return cells;
    }
    void markPad(std::uint8_t* grid, std::size_t pad, const Shape& shape, double reach, std::uint8_t level) {
        if (beside(shape, reach)) return;
        for (int cell : padCells(pad, shape, reach)) {
            if (grid[cell] < level && counts(cell)) grid[cell] = level;
        }
    }
    // The same for a track or a via, known by where it lies and how wide it is: one taken out to let
    // another net through and laid again later is not worked out a second time.
    void markLaid(std::uint8_t* grid, const CopperItem& item, double reach, std::uint8_t level) { markCapsule(grid, item.shape, reach, level); }
    void markCapsule(std::uint8_t* grid, const Shape& capsule, double reach, std::uint8_t level) {
        if (beside(capsule, reach)) return;
        // Tracks, vias and holes are capsules: two ends and a radius say all of the shape.
        if (capsule.kind != Shape::Kind::Capsule) {
            mark(grid, capsule, reach, level);
            return;
        }
        std::array<double, 6> key{capsule.a.x, capsule.a.y, capsule.b.x, capsule.b.y, capsule.r, reach};
        auto found = m_laidCells.find(key);
        if (found == m_laidCells.end()) {
            std::vector<int> cells;
            const double g = static_cast<double>(m_grid);
            const Shape& shape = capsule;
            const int x0 = std::max(0, static_cast<int>(std::floor((shape.min().x - reach - static_cast<double>(m_originX)) / g)));
            const int x1 = std::min(m_width - 1, static_cast<int>(std::ceil((shape.max().x + reach - static_cast<double>(m_originX)) / g)));
            const int y0 = std::max(0, static_cast<int>(std::floor((shape.min().y - reach - static_cast<double>(m_originY)) / g)));
            const int y1 = std::min(m_height - 1, static_cast<int>(std::ceil((shape.max().y + reach - static_cast<double>(m_originY)) / g)));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    if (core::distance({cellX(x), cellY(y)}, shape) < reach) cells.push_back(y * m_width + x);
                }
            }
            found = m_laidCells.emplace(key, std::move(cells)).first;
        }
        for (int cell : found->second) {
            if (grid[cell] < level && counts(cell)) grid[cell] = level;
        }
    }

    // Fills the grids with everything the tracks and vias of `net` must keep away from.
    void buildGrids(int net) {
        m_blocksFor = -1;
        m_net = net;
        const double g = static_cast<double>(m_grid);
        // A net whose class asks for an impedance is as wide on each layer as that takes there.
        std::vector<double> halfOn(static_cast<std::size_t>(m_layers));
        for (int layer = 0; layer < m_layers; ++layer) halfOn[static_cast<std::size_t>(layer)] = static_cast<double>(widthOn(net, layer)) / 2;
        const double halfVia = static_cast<double>(m_board.viaDiameterOf(net)) / 2;
        const double edge = static_cast<double>(m_board.rules.edgeClearance);
        const double holeGap = static_cast<double>(m_board.rules.holeClearance);

        // A track is checked at cell centres only. Between two neighbouring
        // centres it can come closer to an obstacle than at either of them,
        // by at most this much, so the reach is widened to make up for it.
        const auto widened = [&](double reach) { return std::sqrt(reach * reach + g * g / 2) + kSlack; };

        // A track across another net's pour cuts the pour apart, so it costs
        // more there: signals keep to the other layers where they can.
        // Only where the pour is: a pour over a part of the board leaves the rest of its layer
        // as cheap as any other, so the signals use it.
        m_layerCost.assign(m_layers, 1.0f);
        // What the rules say each layer is for: a power layer is as dear as one under a pour.
        m_layerUse.assign(m_layers, core::LayerUse::Any);
        for (int layer = 0; layer < m_layers && layer < static_cast<int>(m_board.rules.layerUse.size()); ++layer) {
            m_layerUse[layer] = m_board.rules.layerUse[static_cast<std::size_t>(layer)];
            if (m_layerUse[layer] == core::LayerUse::Power) m_layerCost[layer] = kPourLayerCost;
        }
        if (m_zoneCells.size() != m_board.zones.size()) {
            // Which cells each pour covers; worked out once, the outlines do not change while routing.
            m_zoneCells.assign(m_board.zones.size(), {});
            m_zoneWhole.assign(m_board.zones.size(), 0);
            for (std::size_t z = 0; z < m_board.zones.size(); ++z) {
                const core::Zone& zone = m_board.zones[z];
                if (zone.outline.size() < 3) {
                    m_zoneWhole[z] = 1;  // the whole board
                    continue;
                }
                for (int cell = 0; cell < m_cells; ++cell) {
                    if (core::insidePolygon({cellX(cell % m_width), cellY(cell / m_width)}, zone.outline)) m_zoneCells[z].push_back(cell);
                }
                // A pour that covers nearly all cells is taken as the whole layer: nothing to tell apart.
                if (m_zoneCells[z].size() * 10 > static_cast<std::size_t>(m_cells) * 9) {
                    m_zoneWhole[z] = 1;
                    m_zoneCells[z].clear();
                }
            }
        }
        m_pour.clear();
        for (std::size_t z = 0; z < m_board.zones.size(); ++z) {
            const core::Zone& zone = m_board.zones[z];
            if (zone.net == net || zone.layer < 0 || zone.layer >= m_layers) continue;
            if (m_zoneWhole[z]) {
                m_layerCost[zone.layer] = kPourLayerCost;
                continue;
            }
            if (m_pour.empty()) m_pour.assign(static_cast<std::size_t>(m_cells) * m_layers, 0);
            for (int cell : m_zoneCells[z]) m_pour[static_cast<std::size_t>(zone.layer) * m_cells + cell] = 1;
        }

        // What does not depend on the net but for the width of its track and via - the edge of the board, holes
        // without copper, cutouts and keepouts - is worked out once for each such pair and copied after that.
        std::vector<double> sizes = halfOn;
        sizes.push_back(halfVia);
        // With blind vias a via has a grid of its own on each layer as well: what is in the way of a via there.
        const bool spans = !m_spans.empty();
        const auto viaOn = [&](int layer) { return &m_viaOn[static_cast<std::size_t>(layer) * m_cells]; };
        // Marks what keeps a via away on every layer: the through grid and, with blind vias, each layer's.
        const auto markVia = [&](const Shape& shape, double reach, std::uint8_t level, int onlyLayer) {
            if (onlyLayer < 0) mark(m_via.data(), shape, reach, level);
            if (!spans) return;
            for (int layer = 0; layer < m_layers; ++layer) {
                if (onlyLayer < 0 || onlyLayer == layer) mark(viaOn(layer), shape, reach, level);
            }
        };
        if (const auto base = m_baseGrids.find(sizes); base != m_baseGrids.end()) {
            m_track = base->second.track;
            m_via = base->second.via;
            m_viaOn = base->second.viaOn;
        } else {
            m_track.assign(static_cast<std::size_t>(m_cells) * m_layers, kFree);
            m_via.assign(m_cells, kFree);
            m_viaOn.assign(spans ? static_cast<std::size_t>(m_cells) * m_layers : 0, kFree);
            for (int cell = 0; cell < m_cells; ++cell) {
                if (!m_inside[cell]) {
                    m_via[cell] = kHard;
                    for (int layer = 0; spans && layer < m_layers; ++layer) viaOn(layer)[cell] = kHard;
                    for (int layer = 0; layer < m_layers; ++layer) {
                        m_track[static_cast<std::size_t>(layer) * m_cells + cell] = kHard;
                    }
                }
            }
            for (std::size_t i = 0; i < m_board.outline.size() && m_board.outline.size() >= 3; ++i) {
                const Shape side = Shape::capsule(core::toVec(m_board.outline[i]),
                    core::toVec(m_board.outline[(i + 1) % m_board.outline.size()]), 0);
                for (int layer = 0; layer < m_layers; ++layer) {
                    perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { mark(&m_track[static_cast<std::size_t>(layer) * m_cells], side, widened(edge + half), kHard); });
                }
                perVia(net, [&](double halfVia, double) { markVia(side, edge + halfVia + kSlack, kHard, -1); });
            }
            for (const Shape& hole : core::mechanicalHoles(m_board)) {
                for (int layer = 0; layer < m_layers; ++layer) {
                    perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { mark(&m_track[static_cast<std::size_t>(layer) * m_cells], hole, widened(holeGap + half), kHard); });
                }
                perVia(net, [&](double halfVia, double) { markVia(hole, holeGap + halfVia + kSlack, kHard, -1); });
            }
            // The openings cut through the board: nothing inside, and the edge clearance around them.
            for (const std::vector<Point>& cutout : m_board.cutouts) {
                if (cutout.size() < 3) {
                    continue;
                }
                const double edgeGap = static_cast<double>(m_board.rules.edgeClearance);
                for (int cell = 0; cell < m_cells; ++cell) {
                    if (m_inside[cell] && core::insidePolygon({cellX(cell % m_width), cellY(cell / m_width)}, cutout)) {
                        m_via[cell] = kHard;
                        for (int layer = 0; spans && layer < m_layers; ++layer) viaOn(layer)[cell] = kHard;
                        for (int layer = 0; layer < m_layers; ++layer) {
                            m_track[static_cast<std::size_t>(layer) * m_cells + cell] = kHard;
                        }
                    }
                }
                for (std::size_t i = 0; i < cutout.size(); ++i) {
                    const Shape side = Shape::capsule(core::toVec(cutout[i]), core::toVec(cutout[(i + 1) % cutout.size()]), 0);
                    for (int layer = 0; layer < m_layers; ++layer) {
                        perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { mark(&m_track[static_cast<std::size_t>(layer) * m_cells], side, widened(edgeGap + half), kHard); });
                    }
                    perVia(net, [&](double halfVia, double) { markVia(side, edgeGap + halfVia + kSlack, kHard, -1); });
                }
            }
            // Areas the user keeps free of copper.
            for (const core::Keepout& keepout : m_board.keepouts) {
                if (keepout.outline.size() < 3 || (!keepout.keepsTracks() && !keepout.keepsVias())) {
                    continue;
                }
                const bool tracks = keepout.keepsTracks(), vias = keepout.keepsVias();
                for (int cell = 0; cell < m_cells; ++cell) {
                    if (m_inside[cell] && core::insidePolygon({cellX(cell % m_width), cellY(cell / m_width)}, keepout.outline)) {
                        if (vias) m_via[cell] = kHard;
                        for (int layer = 0; layer < m_layers; ++layer) {
                            if (keepout.layer < 0 || keepout.layer == layer) {
                                if (tracks) m_track[static_cast<std::size_t>(layer) * m_cells + cell] = kHard;
                                if (spans && vias) viaOn(layer)[cell] = kHard;
                            }
                        }
                    }
                }
                for (std::size_t i = 0; i < keepout.outline.size(); ++i) {
                    const Shape side = Shape::capsule(core::toVec(keepout.outline[i]), core::toVec(keepout.outline[(i + 1) % keepout.outline.size()]), 0);
                    for (int layer = 0; tracks && layer < m_layers; ++layer) {
                        if (keepout.layer < 0 || keepout.layer == layer) {
                            perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { mark(&m_track[static_cast<std::size_t>(layer) * m_cells], side, widened(half), kHard); });
                        }
                    }
                    if (vias) perVia(net, [&](double halfVia, double) { mark(m_via.data(), side, halfVia + kSlack, kHard); });
                    for (int layer = 0; spans && vias && layer < m_layers; ++layer) {
                        if (keepout.layer < 0 || keepout.layer == layer) perVia(net, [&](double halfVia, double) { mark(viaOn(layer), side, halfVia + kSlack, kHard); });
                    }
                }
            }
            m_baseGrids[sizes] = {m_track, m_via, m_viaOn};
        }
        // Outside the window nothing is free, and copper that lies there is not marked.
        Vec2 windowLow{-1e300, -1e300}, windowHigh{1e300, 1e300};
        if (windowed()) {
            for (int y = 0; y < m_height; ++y) {
                const bool row = y >= m_winY0 && y <= m_winY1;
                for (int x = 0; x < m_width; ++x) {
                    if (row && x >= m_winX0 && x <= m_winX1) {
                        x = m_winX1;
                        continue;
                    }
                    const int cell = y * m_width + x;
                    m_via[cell] = kHard;
                    for (int layer = 0; spans && layer < m_layers; ++layer) viaOn(layer)[cell] = kHard;
                    for (int layer = 0; layer < m_layers; ++layer) m_track[static_cast<std::size_t>(layer) * m_cells + cell] = kHard;
                }
            }
            windowLow = {cellX(m_winX0) - g, cellY(m_winY0) - g};
            windowHigh = {cellX(m_winX1) + g, cellY(m_winY1) + g};
        }
        // The farthest any copper reaches into the grids of this net.
        double farthest = halfVia;
        for (double half : halfOn) farthest = std::max(farthest, half);
        for (const auto& [diameter, drill] : m_areaVias) farthest = std::max(farthest, static_cast<double>(diameter) / 2);
        for (const core::Coord width : m_areaWidths) farthest = std::max(farthest, static_cast<double>(width) / 2);
        if (windowed()) {
            const core::Coord widest = m_board.widestClearance();
            farthest = widened(static_cast<double>(widest) + farthest + static_cast<double>(m_board.rules.holeToHole)) + g;
        }
        std::size_t padNumber = 0;   // pads come in one order every time: the footprints stay as they are
        for (const CopperItem& item : m_copper) {
            if (item.kind == CopperItem::Kind::Zone) {
                continue;  // poured copper gives way: it is poured again around the tracks
            }
            const bool isPad = item.kind == CopperItem::Kind::Pad;
            const std::size_t pad = isPad ? padNumber++ : 0;
            if (windowed()) {
                const Vec2 low = item.shape.min(), high = item.shape.max();
                if (high.x + farthest < windowLow.x || low.x - farthest > windowHigh.x || high.y + farthest < windowLow.y || low.y - farthest > windowHigh.y) {
                    continue;
                }
            }
            if (item.net == net) {
                // No via inside a surface-mount pad, not even of the same net:
                // solder would run into the hole.
                if (isPad && item.layer >= 0) {
                    perVia(net, [&](double halfVia, double) { markPad(m_via.data(), pad, item.shape, halfVia + kSlack, kHard); });
                    // A buried via under it is no via in the pad: only the pad's own layer.
                    if (spans && item.layer < m_layers) perVia(net, [&](double halfVia, double) { markPad(viaOn(item.layer), pad, item.shape, halfVia + kSlack, kHard); });
                }
                continue;
            }
            const std::uint8_t level = isSoft(item) ? kSoft : kHard;
            // Between two nets the larger clearance of their classes counts.
            // An area with a wider clearance around this copper is kept; a tighter one is used for copper wholly inside it.
            const double clearance = static_cast<double>(gapTo(net, item, item.layer));
            for (int layer = 0; layer < m_layers; ++layer) {
                if (item.onLayer(layer)) {
                    if (isPad) {
                        perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { markPad(&m_track[static_cast<std::size_t>(layer) * m_cells], pad, item.shape, widened(clearance + half), level); });
                    } else {
                        perTrack(layer, halfOn[static_cast<std::size_t>(layer)], [&](double half) { markLaid(&m_track[static_cast<std::size_t>(layer) * m_cells], item, widened(clearance + half), level); });
                    }
                }
            }
            if (isPad) {
                perVia(net, [&](double halfVia, double) { markPad(m_via.data(), pad, item.shape, clearance + halfVia + kSlack, level); });
            } else {
                perVia(net, [&](double halfVia, double) { markLaid(m_via.data(), item, clearance + halfVia + kSlack, level); });
            }
            for (int layer = 0; spans && layer < m_layers; ++layer) {
                if (!item.onLayer(layer)) continue;
                if (isPad) {
                    perVia(net, [&](double halfVia, double) { markPad(viaOn(layer), pad, item.shape, clearance + halfVia + kSlack, level); });
                } else {
                    perVia(net, [&](double halfVia, double) { markLaid(viaOn(layer), item, clearance + halfVia + kSlack, level); });
                }
            }
        }
        // A new via keeps the wall between drilled holes from every hole there is, of any net:
        // the holes of vias and of through-hole pads.
        const double wall = static_cast<double>(m_board.rules.holeToHole);
        if (wall > 0) {
            // Holes are kept apart on every layer: a blind hole and a through one near it are drilled into one board.
            const auto markHole = [&](const Shape& hole) {
                perVia(net, [&](double, double ownDrill) {
                    markCapsule(m_via.data(), hole, wall + ownDrill + kSlack, kHard);
                    for (int layer = 0; spans && layer < m_layers; ++layer) markCapsule(viaOn(layer), hole, wall + ownDrill + kSlack, kHard);
                });
            };
            for (const core::Via& via : m_board.vias) {
                markHole(Shape::circle(core::toVec(via.position), static_cast<double>(via.drill) / 2));
            }
            for (const core::Footprint& footprint : m_board.footprints) {
                for (const core::Pad& pad : footprint.pads) {
                    if (pad.drill > 0) markHole(Shape::circle(core::toVec(core::padPosition(footprint, pad)), static_cast<double>(pad.drill) / 2));
                }
            }
        }
    }

    // ---- joining a conductor ---------------------------------------------

    // True when a short track from an attach point to a cell centre keeps the rules.
    // The width a track may narrow to where it leaves a pad between close neighbours (neck-down):
    // the narrowest track of the rules, when the net is drawn wider than that; 0 = no narrowing.
    core::Coord neckWidth(int net) const {
        const core::Coord narrowest = m_board.rules.neckWidthUsed();
        return narrowest > 0 && narrowest < m_board.trackWidthOf(net) ? narrowest : 0;
    }

    bool stubClear(int net, int layer, Vec2 a, Vec2 b, bool soft, core::Coord width = 0) const {
        if (width <= 0 && !m_areaWidths.empty()) {
            // Parted where an area has a width of its own, as addTrack() lays it.
            const auto rounded = [](Vec2 p) { return Point{static_cast<core::Coord>(std::llround(p.x)), static_cast<core::Coord>(std::llround(p.y))}; };
            const std::vector<core::Track> pieces = core::trackPieces(m_board, net, layer, rounded(a), rounded(b), widthOn(net, layer));
            for (const core::Track& piece : pieces) {
                if (!stubClear(net, layer, core::toVec(piece.a), core::toVec(piece.b), soft, piece.width)) return false;
            }
            if (!pieces.empty()) return true;
        }
        const double half = static_cast<double>(width > 0 ? width : widthOn(net, layer)) / 2;
        const Shape stub = Shape::capsule(a, b, half);
        const bool boxed = m_copperLow.size() == m_copper.size();
        const double lowX = std::min(a.x, b.x) - half, highX = std::max(a.x, b.x) + half, lowY = std::min(a.y, b.y) - half, highY = std::max(a.y, b.y) + half;
        const auto inTheWay = [&](std::size_t i) {
            const CopperItem& item = m_copper[i];
            if (item.net == net || !item.onLayer(layer) || (soft && isSoft(item)) ||
                item.kind == CopperItem::Kind::Zone) {
                return false;
            }
            const double gap = static_cast<double>(gapTo(net, item, layer)) + kSlack;
            if (boxed && (m_copperLow[i].x > highX + gap || m_copperHigh[i].x < lowX - gap || m_copperLow[i].y > highY + gap || m_copperHigh[i].y < lowY - gap)) {
                return false;  // too far to matter
            }
            return core::distance(stub, item.shape) < gap;
        };
        if (boxed && m_binned == m_copper.size() && m_binsAcross > 0) {
            // Only the pieces sorted into the squares the short track lies over: each was put into every square
            // within its box widened by the largest clearance there is, so none that matters is missed.
            const int x0 = binOf(lowX, m_originX, m_binsAcross), x1 = binOf(highX, m_originX, m_binsAcross);
            const int y0 = binOf(lowY, m_originY, m_binsDown), y1 = binOf(highY, m_originY, m_binsDown);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    for (int i : m_bins[static_cast<std::size_t>(y) * m_binsAcross + x]) {
                        if (inTheWay(static_cast<std::size_t>(i))) return false;
                    }
                }
            }
        } else {
            for (std::size_t i = 0; i < m_copper.size(); ++i) {
                if (inTheWay(i)) return false;
            }
        }
        // Most of an outline is far from a short track: told by the boxes, without measuring.
        const auto far = [&](Vec2 p, Vec2 q, double gap) {
            return std::min(p.x, q.x) > highX + gap || std::max(p.x, q.x) < lowX - gap || std::min(p.y, q.y) > highY + gap || std::max(p.y, q.y) < lowY - gap;
        };
        for (const Shape& hole : m_holes) {
            if (far(hole.min(), hole.max(), static_cast<double>(m_board.rules.holeClearance) + kSlack)) continue;
            if (core::distance(stub, hole) < static_cast<double>(m_board.rules.holeClearance) + kSlack) {
                return false;
            }
        }
        // The grid knows the cutouts and the areas kept free of tracks at its cells; a short track between a pad and
        // a cell may cross one that lies between them.
        const auto crosses = [&](const std::vector<Point>& outline, double gap) {
            if (outline.size() < 3) return false;
            const auto [left, right] = std::minmax_element(outline.begin(), outline.end(), [](Point p, Point q) { return p.x < q.x; });
            const auto [top, bottom] = std::minmax_element(outline.begin(), outline.end(), [](Point p, Point q) { return p.y < q.y; });
            if (far({static_cast<double>(left->x), static_cast<double>(top->y)}, {static_cast<double>(right->x), static_cast<double>(bottom->y)}, gap + kSlack)) return false;
            if (core::insidePolygon(a, outline) || core::insidePolygon(b, outline)) return true;
            for (std::size_t i = 0; i < outline.size(); ++i) {
                const Vec2 from = core::toVec(outline[i]), to = core::toVec(outline[(i + 1) % outline.size()]);
                if (!far(from, to, gap + kSlack) && core::segmentDistance(a, b, from, to) < gap + half + kSlack) return true;
            }
            return false;
        };
        for (const std::vector<Point>& cutout : m_board.cutouts) {
            if (crosses(cutout, static_cast<double>(m_board.rules.edgeClearance))) return false;
        }
        for (const core::Keepout& keepout : m_board.keepouts) {
            if (keepout.keepsTracks() && (keepout.layer < 0 || keepout.layer == layer) && crosses(keepout.outline, 0)) return false;
        }
        if (m_board.outline.size() >= 3) {
            const double edge = static_cast<double>(m_board.rules.edgeClearance);
            for (std::size_t i = 0; i < m_board.outline.size(); ++i) {
                const Vec2 from = core::toVec(m_board.outline[i]), to = core::toVec(m_board.outline[(i + 1) % m_board.outline.size()]);
                if (far(from, to, edge + kSlack)) continue;
                const Shape side = Shape::capsule(from, to, 0);
                if (core::distance(stub, side) < edge + kSlack) {
                    return false;
                }
            }
        }
        return true;
    }

    // The attach points of one conductor (a set of copper items of the net).
    std::vector<Attach> attachPoints(const std::vector<int>& members) const {
        std::vector<Attach> points;
        for (int index : members) {
            const CopperItem& item = m_copper[index];
            if (item.kind == CopperItem::Kind::Pad) {
                const core::Footprint& footprint = m_board.footprints[item.index];
                const core::Pad& pad = footprint.pads[item.padIndex];
                if (!pad.forms.empty() && item.layer < 0) {   // on each layer to the shape it has there
                    for (int layer = 0; layer < m_layers; ++layer) {
                        if (item.onLayer(layer)) points.push_back({core::padPosition(footprint, pad), layer, 0, 1 << 20, true, item.shape, footprint.reference + "." + pad.name});
                    }
                    continue;
                }
                points.push_back({core::padPosition(footprint, pad), item.layer, 0, 1 << 20, true, item.shape,
                                  footprint.reference + "." + pad.name});
            } else if (item.kind == CopperItem::Kind::Zone) {
                continue;  // poured copper is joined anywhere on it, see zoneSeeds
            } else if (item.kind == CopperItem::Kind::Track) {
                const core::Track& track = m_board.tracks[item.index];
                points.push_back({track.a, track.layer, 0, 1 << 20, false, {}, "track"});
                points.push_back({track.b, track.layer, 0, 1 << 20, false, {}, "track"});
            } else {
                const core::Via& via = m_board.vias[item.index];
                points.push_back({via.position, -1, core::viaFirstLayer(m_board, via), core::viaLastLayer(m_board, via), false, {}, "via"});
            }
        }
        return points;
    }

    // Grid nodes from which a track can reach the attach points.
    // `first` is the index the points have in m_attach.
    std::vector<Seed> seedsOf(int net, const std::vector<Attach>& points, int first, bool soft) const {
        const double g = static_cast<double>(m_grid);
        const std::uint8_t allowed = soft ? kSoft : kFree;
        std::vector<Seed> seeds;
        std::set<int> seen;
        for (std::size_t p = 0; p < points.size(); ++p) {
            const Attach& attach = points[p];
            const Vec2 at = core::toVec(attach.point);
            const double fx = (at.x - static_cast<double>(m_originX)) / g;
            const double fy = (at.y - static_cast<double>(m_originY)) / g;
            std::vector<std::pair<int, int>> cells = {
                {static_cast<int>(std::floor(fx)), static_cast<int>(std::floor(fy))},
                {static_cast<int>(std::ceil(fx)), static_cast<int>(std::floor(fy))},
                {static_cast<int>(std::floor(fx)), static_cast<int>(std::ceil(fy))},
                {static_cast<int>(std::ceil(fx)), static_cast<int>(std::ceil(fy))}};
            if (attach.isPad) {
                // Any cell on the pad will do; on large pads every few cells is enough.
                const int x0 = static_cast<int>(std::ceil((attach.pad.min().x - static_cast<double>(m_originX)) / g));
                const int x1 = static_cast<int>(std::floor((attach.pad.max().x - static_cast<double>(m_originX)) / g));
                const int y0 = static_cast<int>(std::ceil((attach.pad.min().y - static_cast<double>(m_originY)) / g));
                const int y1 = static_cast<int>(std::floor((attach.pad.max().y - static_cast<double>(m_originY)) / g));
                const int step = std::max(1, std::max(x1 - x0, y1 - y0) / 16);
                for (int y = y0; y <= y1; y += step) {
                    for (int x = x0; x <= x1; x += step) {
                        if (core::distance({cellX(x), cellY(y)}, attach.pad) <= 0) {
                            cells.emplace_back(x, y);
                        }
                    }
                }
            }
            const std::size_t had = seeds.size();
            const auto tryCells = [&](const std::vector<std::pair<int, int>>& candidates, bool neckOnly) {
            for (const auto& [x, y] : candidates) {
                if (x < 0 || y < 0 || x >= m_width || y >= m_height) {
                    continue;
                }
                const int cell = y * m_width + x;
                for (int layer = 0; layer < m_layers; ++layer) {
                    if ((attach.layer >= 0 && attach.layer != layer) || layer < attach.firstLayer || layer > attach.lastLayer) {
                        continue;
                    }
                    const int node = layer * m_cells + cell;
                    if (m_track[node] > allowed || seen.count(node)) {
                        continue;
                    }
                    // At full width when there is room; from a pad between close neighbours at the
                    // narrowest width allowed, which costs a little so that full width is taken where it fits.
                    bool neck = false;
                    if (neckOnly || !stubClear(net, layer, at, {cellX(x), cellY(y)}, soft)) {
                        const core::Coord narrow = attach.isPad ? neckWidth(net) : 0;
                        if (narrow <= 0 || std::hypot(at.x - cellX(x), at.y - cellY(y)) > static_cast<double>(m_board.rules.neckLengthUsed()) || !stubClear(net, layer, at, {cellX(x), cellY(y)}, soft, narrow)) {
                            // The middle of the pad may be out of reach - beyond the edge of the board, as on the pads of a
                            // module soldered by its edge: a track may as well end anywhere on the pad.
                            if (!neckOnly && attach.isPad && core::distance({cellX(x), cellY(y)}, attach.pad) <= 0) {
                                seen.insert(node);
                                seeds.push_back({node, -1, static_cast<float>(std::hypot(at.x - cellX(x), at.y - cellY(y)) / g), false});
                            }
                            continue;
                        }
                        neck = true;
                    }
                    seen.insert(node);
                    const float stub = static_cast<float>(std::hypot(at.x - cellX(x), at.y - cellY(y)) / g);
                    seeds.push_back({node, first + static_cast<int>(p), stub + (neck ? 0.5f : 0.0f), neck});
                }
            }
                    };
            tryCells(cells, false);
            // A pad no full-width track can leave (close neighbours on both sides): the free cells a
            // little way off, reached by a narrow track from the middle of the pad.
            if (seeds.size() == had && attach.isPad && neckWidth(net) > 0) {
                const double reach = 1.5 * static_cast<double>(m_board.trackWidthOf(net)) + static_cast<double>(m_board.clearanceOf(net));
                const int x0 = static_cast<int>(std::floor((attach.pad.min().x - reach - static_cast<double>(m_originX)) / g));
                const int x1 = static_cast<int>(std::ceil((attach.pad.max().x + reach - static_cast<double>(m_originX)) / g));
                const int y0 = static_cast<int>(std::floor((attach.pad.min().y - reach - static_cast<double>(m_originY)) / g));
                const int y1 = static_cast<int>(std::ceil((attach.pad.max().y + reach - static_cast<double>(m_originY)) / g));
                std::vector<std::pair<int, int>> ring;
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        const double away = core::distance({cellX(x), cellY(y)}, attach.pad);
                        if (away > 0 && away <= reach) ring.emplace_back(x, y);
                    }
                }
                tryCells(ring, true);
            }
        }
        return seeds;
    }

    // ---- search ----------------------------------------------------------

    // Calls `go` with every node a track can go on to from this one, through a via too (whatever it costs).
    template <typename Go>
    void around(int node, std::uint8_t allowed, const Go& go) const {
        const int cell = node % m_cells, layer = node / m_cells, x = cell % m_width, y = cell / m_width;
        const auto open = [&](int on, int at) { return m_track[static_cast<std::size_t>(on) * m_cells + at] <= allowed; };
        for (int d = m_layerUse[layer] == core::LayerUse::Plane ? 8 : 0; d < 8; ++d) {
            const int nx = x + kDx[d], ny = y + kDy[d];
            if (nx >= 0 && ny >= 0 && nx < m_width && ny < m_height && open(layer, ny * m_width + nx)) go(layer * m_cells + ny * m_width + nx);
        }
        const auto change = [&](int first, int last, const auto& holeFree) {
            for (int other = first; other <= last; ++other) if (!holeFree(other) || (!open(other, cell) && !onlyTracksKeptOut(other, cell))) return;
            for (int other = first; other <= last; ++other) if (other != layer && open(other, cell)) go(other * m_cells + cell);
        };
        for (const auto& [first, last] : m_spans) {
            if (layer >= first && layer <= last) change(first, last, [&](int other) { return m_viaOn[static_cast<std::size_t>(other) * m_cells + cell] <= allowed; });
        }
        if (m_layers > 1 && m_via[cell] <= allowed) change(0, m_layers - 1, [](int) { return true; });
    }

    // True when nothing leads out of the free cells around `from` and none of `to` is among them. Looks only so far
    // (kCloseLook nodes): a pad walled in is found so in no time, where the search would go over all the rest of the
    // board from the other end before it gives up.
    bool closedIn(const std::vector<Seed>& from, const std::vector<Seed>& to, std::uint8_t allowed) {
        if (from.size() > kCloseLook) return false;
        m_closeStamp.resize(static_cast<std::size_t>(m_cells) * m_layers, 0);
        if (m_closeGeneration > std::numeric_limits<std::uint32_t>::max() - 3) std::fill(m_closeStamp.begin(), m_closeStamp.end(), 0u), m_closeGeneration = 0;
        const std::uint32_t goal = ++m_closeGeneration, seen = ++m_closeGeneration;
        for (const Seed& seed : to) m_closeStamp[seed.node] = goal;
        std::vector<int> stack;
        for (const Seed& seed : from) {
            if (m_closeStamp[seed.node] == goal) return false;
            if (m_closeStamp[seed.node] != seen) m_closeStamp[seed.node] = seen, stack.push_back(seed.node);
        }
        bool met = false;
        for (std::size_t looked = 0; !stack.empty() && !met; ++looked) {
            if (looked > kCloseLook) return false;
            const int node = stack.back();
            stack.pop_back();
            around(node, allowed, [&](int next) {
                if (m_closeStamp[next] == goal) met = true;
                if (m_closeStamp[next] == seen) return;
                m_closeStamp[next] = seen;
                stack.push_back(next);
            });
        }
        return !met;
    }
    static constexpr std::size_t kCloseLook = 20'000;
    std::vector<std::uint32_t> m_closeStamp;   // closedIn: which nodes it saw
    std::uint32_t m_closeGeneration = 0;

    // ---- the survey: the board seen from afar -------------------------------------------------------------------

    // Before a search the board is looked at in blocks of kBlock by kBlock cells: which of them can be passed, how dear
    // a step in them is at least (another net's pour, the copper of others, a layer that is to be avoided) and what the
    // way from each block to the targets then costs. A search that knows only the distance spreads over all of the board
    // as soon as the way is dearer than its length; with the survey it goes where the way will be.
    struct Block {
        float step = std::numeric_limits<float>::infinity();   // the cheapest cell in it, infinite = closed
        bool right = false, down = false;                      // can the next block that way be entered
        bool corner = false, corner2 = false;                  // and the one down right, down left
    };
    std::vector<Block> m_blocks;          // by layer
    std::vector<char> m_blockVia;         // 0 no via in the block, 1 one that lifts other nets, 2 a free one
    std::vector<float> m_surveyed;        // by layer and block: what is left to the targets
    std::vector<int> m_surveyTouched;
    float m_surveyFront = 0;              // blocks not looked at are at least this far
    int m_blocksAcross = 0, m_blocksDown = 0;
    int m_blocksFor = -1;                 // the level of copper the blocks were made for, -1 = the grids are new

    void makeBlocks(std::uint8_t allowed) {
        if (m_blocksFor == allowed) return;
        m_blocksFor = allowed;
        m_blocksAcross = (m_width + kBlock - 1) / kBlock, m_blocksDown = (m_height + kBlock - 1) / kBlock;
        const std::size_t blocks = static_cast<std::size_t>(m_blocksAcross) * m_blocksDown;
        m_blocks.assign(blocks * m_layers, {});
        m_blockVia.assign(blocks, 0);
        const int x0 = windowed() ? m_winX0 : 0, x1 = windowed() ? m_winX1 : m_width - 1, y0 = windowed() ? m_winY0 : 0, y1 = windowed() ? m_winY1 : m_height - 1;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const int cell = y * m_width + x;
                char& via = m_blockVia[static_cast<std::size_t>(y / kBlock * m_blocksAcross + x / kBlock)];
                if (!m_spans.empty()) via = 2;
                else if (m_via[cell] <= allowed) via = std::max(via, static_cast<char>(m_via[cell] == kSoft ? 1 : 2));
            }
        }
        for (int layer = 0; layer < m_layers; ++layer) {
            const std::uint8_t* track = m_track.data() + static_cast<std::size_t>(layer) * m_cells;
            Block* of = m_blocks.data() + static_cast<std::size_t>(layer) * blocks;
            const auto open = [&](int x, int y) { return x >= x0 && y >= y0 && x <= x1 && y <= y1 && track[y * m_width + x] <= allowed; };
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const int cell = y * m_width + x;
                    if (track[cell] > allowed) continue;
                    const std::size_t node = static_cast<std::size_t>(layer) * m_cells + cell;
                    Block& block = of[y / kBlock * m_blocksAcross + x / kBlock];
                    float step = (!m_pour.empty() && m_pour[node] ? kPourLayerCost : m_layerCost[layer]) + m_history[node];
                    if (track[cell] == kSoft) step += m_softPenalty * (1 + kFought * m_history[node]);
                    if (!m_reserve.empty() && m_reserve[node] > 0 && m_reserve[node] != m_net) step += kReservePenalty;
                    block.step = std::min(block.step, step);
                    const bool lastX = x % kBlock == kBlock - 1, lastY = y % kBlock == kBlock - 1, firstX = x % kBlock == 0;
                    if (lastX && !block.right) block.right = open(x + 1, y) || (y % kBlock > 0 && open(x + 1, y - 1)) || (!lastY && open(x + 1, y + 1));
                    if (lastY && !block.down) block.down = open(x, y + 1) || (!firstX && open(x - 1, y + 1)) || (!lastX && open(x + 1, y + 1));
                    if (lastY && lastX) block.corner = open(x + 1, y + 1);
                    if (lastY && firstX) block.corner2 = open(x - 1, y + 1);
                }
            }
        }
    }

    // The cost from every block to the nearest target, until the sources nearest to them are reached.
    void surveyFrom(const std::vector<Seed>& targets, const std::vector<Seed>& sources, std::uint8_t allowed, float viaCost) {
        makeBlocks(allowed);
        const int blocks = m_blocksAcross * m_blocksDown;
        constexpr float kFar = std::numeric_limits<float>::infinity();
        if (m_surveyed.size() != m_blocks.size()) m_surveyed.assign(m_blocks.size(), kFar), m_surveyTouched.clear();
        for (int at : m_surveyTouched) m_surveyed[static_cast<std::size_t>(at)] = kFar;
        m_surveyTouched.clear();
        using Entry = std::pair<float, int>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
        const auto blockOf = [&](int node) {
            const int cell = node % m_cells;
            return node / m_cells * blocks + cell / m_width / kBlock * m_blocksAcross + cell % m_width / kBlock;
        };
        const auto reach = [&](int at, float cost) {
            float& known = m_surveyed[static_cast<std::size_t>(at)];
            if (cost >= known) return;
            if (known == kFar) m_surveyTouched.push_back(at);
            known = cost;
            open.emplace(cost, at);
        };
        for (const Seed& seed : targets) reach(blockOf(seed.node), seed.cost);
        std::set<int> wanted;
        for (const Seed& seed : sources) wanted.insert(blockOf(seed.node));
        m_surveyFront = 0;
        float enough = kFar;
        while (!open.empty()) {
            const auto [cost, at] = open.top();
            open.pop();
            if (cost > m_surveyed[static_cast<std::size_t>(at)]) continue;
            m_surveyFront = cost;
            // A little further than the first source: the way starts there or at one that is hardly dearer.
            if (cost > enough) break;
            if (enough == kFar && wanted.count(at)) enough = 1.1f * cost + 4 * kBlock;
            const int layer = at / blocks, block = at % blocks, x = block % m_blocksAcross, y = block / m_blocksAcross;
            const Block* of = m_blocks.data() + static_cast<std::size_t>(layer) * blocks;
            const float here = of[block].step;
            if (m_layerUse[layer] != core::LayerUse::Plane && here < kFar) {
                for (int d = 0; d < 8; ++d) {
                    const int nx = x + kDx[d], ny = y + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= m_blocksAcross || ny >= m_blocksDown) continue;
                    const int next = ny * m_blocksAcross + nx;
                    const Block& there = of[next];
                    if (there.step == kFar) continue;
                    const auto across = [&](int bx, int by) { return of[by * m_blocksAcross + bx].right; };
                    const auto along = [&](int bx, int by) { return of[by * m_blocksAcross + bx].down; };
                    const int lowX = std::min(x, nx), lowY = std::min(y, ny);
                    bool way = false;
                    if (kDy[d] == 0) way = across(lowX, y);
                    else if (kDx[d] == 0) way = along(x, lowY);
                    else {
                        way = (across(lowX, y) && along(nx, lowY)) || (along(x, lowY) && across(lowX, ny));
                        way = way || (kDx[d] == kDy[d] ? of[lowY * m_blocksAcross + lowX].corner : of[lowY * m_blocksAcross + lowX + 1].corner2);
                    }
                    if (!way) continue;
                    float step = ((d & 1) ? 1.41421356f : 1.0f) * kBlock * (here + there.step) / 2;
                    if (m_layerUse[layer] == core::LayerUse::Horizontal && kDy[d] != 0) step *= kDx[d] != 0 ? kAslant : kAcross;
                    else if (m_layerUse[layer] == core::LayerUse::Vertical && kDx[d] != 0) step *= kDy[d] != 0 ? kAslant : kAcross;
                    reach(layer * blocks + next, cost + step);
                }
            }
            if (m_layers > 1 && m_blockVia[static_cast<std::size_t>(block)] > 0) {
                const float step = viaCost + (m_blockVia[static_cast<std::size_t>(block)] == 1 ? std::max(kSoftPenalty, m_softPenalty) : 0.0f);
                for (int other = 0; other < m_layers; ++other) {
                    if (other != layer && m_blocks[static_cast<std::size_t>(other) * blocks + block].step < kFar) reach(other * blocks + block, cost + step);
                }
            }
        }
    }

    // What the survey says is left from a node: by the block next to it that is the best way on.
    float surveyed(int node) const {
        const int blocks = m_blocksAcross * m_blocksDown, layer = node / m_cells, cell = node % m_cells;
        const int x = cell % m_width, y = cell / m_width, bx = x / kBlock, by = y / kBlock;
        float best = std::numeric_limits<float>::infinity();
        const float mine = std::min(m_blocks[static_cast<std::size_t>(layer) * blocks + by * m_blocksAcross + bx].step, kPourLayerCost);
        for (int ny = std::max(0, by - 1); ny <= std::min(m_blocksDown - 1, by + 1); ++ny) {
            for (int nx = std::max(0, bx - 1); nx <= std::min(m_blocksAcross - 1, bx + 1); ++nx) {
                const float there = std::min(m_surveyFront, m_surveyed[static_cast<std::size_t>(layer * blocks + ny * m_blocksAcross + nx)]);
                const float dx = std::abs(static_cast<float>(x) + 0.5f - (static_cast<float>(nx) + 0.5f) * kBlock), dy = std::abs(static_cast<float>(y) + 0.5f - (static_cast<float>(ny) + 0.5f) * kBlock);
                best = std::min(best, there + mine * (std::max(dx, dy) + 0.41421356f * std::min(dx, dy)));
            }
        }
        return std::max(0.0f, best - kSurveySlack * mine);
    }

    // Cheapest path from any source to any target, as nodes from source to target.
    std::vector<int> search(const std::vector<Seed>& sources, const std::vector<Seed>& targets, bool soft) {
        const std::uint8_t allowed = soft ? kSoft : kFree;
        if (sources.empty() || targets.empty() || closedIn(targets, sources, allowed) || closedIn(sources, targets, allowed)) return {};
        const float viaCost = static_cast<float>(m_options.viaCostMm * 1e6 / static_cast<double>(m_grid));
        // How many steps apart two vias of one track must be: their holes and the wall between them.
        core::Coord drill = m_board.rules.viaDrill;
        for (const core::NetClass& netClass : m_board.rules.classes) drill = std::max(drill, netClass.viaDrill);
        const int viaReach = static_cast<int>(std::ceil(static_cast<double>(drill + m_board.rules.holeToHole) / static_cast<double>(m_grid))) + 1;
        const std::size_t nodes = static_cast<std::size_t>(m_cells) * m_layers;
        // A turn costs something, so the cheapest way to a cell is not always the start of the cheapest way on from it:
        // one a little dearer may already run in the direction it goes on in. Each cell is therefore kept once for each
        // direction it is reached in (and once for a start or a via). On a very large grid the memory for that is not
        // taken and a cell is kept once, as cheap as it was reached first.
        const int ways = (m_options.directions || m_everyDirection) && nodes <= kMostTurnNodes ? 9 : 1;
        const std::size_t states = nodes * static_cast<std::size_t>(ways);
        const auto stateOf = [ways](int node, int direction) { return ways == 1 ? node : node * ways + (direction >= 0 ? direction : 8); };

        // The arrays are as large as the board and a search usually touches a small part of them: a node
        // is made new the first time a search touches it, not all of them before every search.
        if (m_states.size() != states || m_nodes.size() != nodes) {
            m_states.assign(states, {});
            m_nodes.assign(nodes, {});
            m_generation = 0;
        }
        if (++m_generation == 0) {
            std::fill(m_states.begin(), m_states.end(), SearchState{});
            std::fill(m_nodes.begin(), m_nodes.end(), SearchNode{});
            m_generation = 1;
        }
        const auto nodeAt = [&](int node) -> SearchNode& {
            SearchNode& at = m_nodes[static_cast<std::size_t>(node)];
            if (at.stamp != m_generation) at = {m_generation, std::numeric_limits<float>::infinity(), -1.0f, -1.0f, false};
            return at;
        };
        const auto stateAt = [&](int state) -> SearchState& {
            SearchState& at = m_states[static_cast<std::size_t>(state)];
            if (at.stamp != m_generation) at = {m_generation, std::numeric_limits<float>::infinity(), -1, -1};
            return at;
        };

        int minX = m_width, minY = m_height, maxX = -1, maxY = -1;
        std::vector<char> targetOn(static_cast<std::size_t>(m_layers), 0);
        for (const Seed& seed : targets) {
            nodeAt(seed.node).targetCost = seed.cost;
            targetOn[static_cast<std::size_t>(seed.node / m_cells)] = 1;
            const int cell = seed.node % m_cells;
            minX = std::min(minX, cell % m_width);
            maxX = std::max(maxX, cell % m_width);
            minY = std::min(minY, cell / m_width);
            maxY = std::max(maxY, cell / m_width);
        }
        const auto apart = [&](int cell) {
            const int x = cell % m_width;
            const int y = cell / m_width;
            const int dx = std::max({minX - x, 0, x - maxX});
            const int dy = std::max({minY - y, 0, y - maxY});
            return static_cast<float>(std::max(dx, dy)) + 0.41421356f * static_cast<float>(std::min(dx, dy));
        };

        // What is left at least: on a layer without a pad to reach a via has to come, and on one that is dear to run on
        // either the whole way is dear or a via leads to a cheaper one.
        const float cheapestLayer = *std::min_element(m_layerCost.begin(), m_layerCost.end());
        const auto estimate = [&](int node) {
            const std::size_t layer = static_cast<std::size_t>(node / m_cells);
            const float steps = apart(node % m_cells), elsewhere = viaCost + cheapestLayer * steps;
            return targetOn[layer] ? std::min(m_layerCost[layer] * steps, elsewhere) : elsewhere;
        };

        using Entry = std::pair<float, int>;
        float nearest = std::numeric_limits<float>::infinity();
        for (const Seed& seed : sources) nearest = std::min(nearest, seed.cost + apart(seed.node % m_cells));
        const bool survey = nearest >= kSurveyFrom;
        if (survey) surveyFrom(targets, sources, allowed, viaCost);
        const auto left = [&](int node) {
            SearchNode& at = nodeAt(node);
            if (at.left < 0) at.left = survey ? std::max(estimate(node), surveyed(node)) : estimate(node);
            return at.left;
        };
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
        for (const Seed& seed : sources) {
            const int state = stateOf(seed.node, -1);
            if (SearchState& at = stateAt(state); seed.cost < at.cost) {
                at.cost = seed.cost;
                SearchNode& there = nodeAt(seed.node);
                there.cheapest = std::min(there.cheapest, seed.cost);
                open.emplace(seed.cost + left(seed.node), state);
            }
        }
        // The longest way a bounded search still takes: three times the straight one and 25 mm more,
        // with room for some vias.
        const float bound = !soft && m_boundDetours ? 3.0f * nearest + static_cast<float>(25e6 / static_cast<double>(m_grid)) + 4 * viaCost
                                                    : std::numeric_limits<float>::infinity();

        // Reaches a state at a cost. A way dearer than the cheapest to its cell by more than the sharpest turn cannot be
        // the start of a better one: the cheapest turns and is ahead.
        const auto reach = [&](int node, int direction, float cost, int from) {
            const int state = stateOf(node, direction);
            SearchNode& there = nodeAt(node);
            if (ways > 1 && cost >= there.cheapest + kTurn90) return;
            SearchState& at = stateAt(state);
            if (cost >= at.cost) return;
            at.cost = cost;
            at.parent = from;
            at.direction = static_cast<std::int8_t>(direction);
            there.cheapest = std::min(there.cheapest, cost);
            open.emplace(cost + left(node), state);
        };

        int found = -1;
        int popped = 0;
        while (!open.empty()) {
            // A long search asks the window now and then whether to go on: Stop is felt within a moment,
            // not only between two nets.
            if ((++popped & 0xFFFF) == 0 && stopAsked()) break;
            const auto [priority, entry] = open.top();
            open.pop();
            if (entry < 0) {
                found = -1 - entry;  // the cheapest way to a pad, its last short track included
                break;
            }
            if (priority > bound) break;
            const int state = entry;
            const int node = state / ways;
            const int cell = node % m_cells;
            const int layer = node / m_cells;
            const float cost = m_states[static_cast<std::size_t>(state)].cost;
            const int came = m_states[static_cast<std::size_t>(state)].direction;
            if (priority > cost + left(node) + 1e-2f) {
                continue;  // an older, worse entry for this node
            }
            SearchNode& here = m_nodes[static_cast<std::size_t>(node)];
            if (ways > 1 && cost >= here.cheapest + kTurn90) continue;   // a cheaper way got there since
            if (here.targetCost >= 0 && !here.finished) {
                // Reaching the cell is not the end: the short track from here
                // to the pad counts too, so pads are entered the short way.
                here.finished = true;
                open.emplace(cost + here.targetCost, -1 - state);
            }
            const int x = cell % m_width;
            const int y = cell / m_width;
            // A plane carries no tracks: a via passes it, and its own net is joined where it meets the pour.
            for (int d = m_layerUse[layer] == core::LayerUse::Plane ? 8 : 0; d < 8; ++d) {
                const int nx = x + kDx[d];
                const int ny = y + kDy[d];
                if (nx < 0 || ny < 0 || nx >= m_width || ny >= m_height) {
                    continue;
                }
                const int next = layer * m_cells + ny * m_width + nx;
                const std::uint8_t level = m_track[next];
                if (level > allowed) {
                    continue;
                }
                float step = ((d & 1) ? 1.41421356f : 1.0f) * (!m_pour.empty() && m_pour[next] ? kPourLayerCost : m_layerCost[layer]);
                // Against the direction of the layer: across it at twice the price, aslant a little dearer.
                if (m_layerUse[layer] == core::LayerUse::Horizontal && kDy[d] != 0) step *= kDx[d] != 0 ? kAslant : kAcross;
                else if (m_layerUse[layer] == core::LayerUse::Vertical && kDx[d] != 0) step *= kDy[d] != 0 ? kAslant : kAcross;
                if (level == kSoft) {
                    step += m_softPenalty * (1 + kFought * m_history[next]);
                }
                if (!m_reserve.empty() && m_reserve[next] > 0 && m_reserve[next] != m_net) {
                    step += kReservePenalty;
                }
                step += m_history[next];
                if (came >= 0 && came != d) {
                    const int turn = std::min(std::abs(came - d), 8 - std::abs(came - d));
                    step += turn == 1 ? kTurn45 : kTurn90;
                }
                reach(next, d, cost + step, state);
            }
            // Change layer through a via - not right after one: one via takes the track to any layer it joins.
            const bool afterVia = came == kByVia;
            // Not a second via a step or two after the last one of this very track: the two holes
            // would be drilled into each other. The way back is short, so this costs little.
            const auto viaNearBy = [&]() {
                for (int back = state, steps = 0; steps < viaReach && m_states[static_cast<std::size_t>(back)].parent >= 0; ++steps) {
                    const int before = m_states[static_cast<std::size_t>(back)].parent;
                    const int there = before / ways % m_cells;
                    if (there == back / ways % m_cells && there != cell) return true;  // a layer change close by
                    back = before;
                }
                return false;
            };
            // Blind and buried vias: the layers they join must be free there, the others need not be.
            if (!m_spans.empty() && !afterVia) {
                bool checkedNear = false, near = false;
                for (const auto& [first, last] : m_spans) {
                    if (layer < first || layer > last) continue;
                    bool free = true, soft = false;
                    for (int other = first; other <= last && free; ++other) {
                        const std::uint8_t track = m_track[other * m_cells + cell], hole = m_viaOn[static_cast<std::size_t>(other) * m_cells + cell];
                        free = track <= allowed && hole <= allowed;
                        soft = soft || hole == kSoft;
                    }
                    if (!free) continue;
                    if (!checkedNear) near = viaNearBy(), checkedNear = true;
                    if (near) break;
                    const float step = viaCost + (soft ? std::max(kSoftPenalty, m_softPenalty) : 0.0f);
                    for (int other = first; other <= last; ++other) {
                        const int next = other * m_cells + cell;
                        if (other == layer) continue;
                        reach(next, kByVia, cost + step, state);
                    }
                }
            }
            if (m_layers > 1 && !afterVia && m_via[cell] <= allowed) {
                bool free = true;
                for (int other = 0; other < m_layers && free; ++other) {
                    free = m_track[other * m_cells + cell] <= allowed || onlyTracksKeptOut(other, cell);
                }
                if (free && viaNearBy()) free = false;
                if (free) {
                    const float step = viaCost + (m_via[cell] == kSoft ? std::max(kSoftPenalty, m_softPenalty) : 0.0f);
                    for (int other = 0; other < m_layers; ++other) {
                        const int next = other * m_cells + cell;
                        if (other == layer || m_track[next] > allowed) continue;
                        reach(next, kByVia, cost + step, state);
                    }
                }
            }
        }

        std::vector<int> path;
        for (int state = found; state >= 0; state = m_states[static_cast<std::size_t>(state)].parent) {
            path.push_back(state / ways);
        }
        std::reverse(path.begin(), path.end());
        return path;
    }

    // ---- writing copper ----------------------------------------------------

    // Whether no track may be here because of an area that keeps tracks out and lets vias through. A via passes
    // such a layer and only cannot be left on it; what else stands in its way is in the grid of the vias.
    bool onlyTracksKeptOut(int layer, int cell) const {
        const Vec2 at{cellX(cell % m_width), cellY(cell / m_width)};
        for (const core::Keepout& keepout : m_board.keepouts) {
            if (!keepout.keepsTracks() || keepout.keepsVias() || keepout.outline.size() < 3) continue;
            if ((keepout.layer < 0 || keepout.layer == layer) && core::insidePolygon(at, keepout.outline)) return true;
        }
        return false;
    }

    void addTrack(int net, int layer, Point a, Point b, core::Coord width = 0) {
        if (a == b) {
            return;
        }
        if (width <= 0 && !m_areaWidths.empty()) {
            for (const core::Track& piece : core::trackPieces(m_board, net, layer, a, b, widthOn(net, layer))) {
                m_board.tracks.push_back(piece);
                m_madeTrack.push_back(1);
            }
            return;
        }
        m_board.tracks.push_back({net, layer, a, b, width > 0 ? width : widthOn(net, layer)});
        m_madeTrack.push_back(1);
    }

    // Turns a path of grid nodes into tracks and vias.
    void emitPath(int net, const std::vector<int>& path) {
        std::size_t start = 0;
        for (std::size_t i = 1; i <= path.size(); ++i) {
            const bool end = i == path.size();
            const bool layerChange = !end && path[i] / m_cells != path[i - 1] / m_cells;
            bool bend = false;
            if (!end && !layerChange && i >= start + 2) {
                const Point p0 = cellPoint(path[i - 2] % m_cells);
                const Point p1 = cellPoint(path[i - 1] % m_cells);
                const Point p2 = cellPoint(path[i] % m_cells);
                bend = (p1.x - p0.x) != (p2.x - p1.x) || (p1.y - p0.y) != (p2.y - p1.y);
            }
            if (end || layerChange || bend) {
                addTrack(net, path[start] / m_cells, cellPoint(path[start] % m_cells), cellPoint(path[i - 1] % m_cells));
                start = i - 1;
            }
            if (layerChange) {
                // A via of the net that already stands there is used, not drilled a second time.
                const Point at = cellPoint(path[i] % m_cells);
                // A blind or buried one only when it joins both layers of this change.
                const int above = static_cast<int>(path[i - 1] / m_cells), below = static_cast<int>(path[i] / m_cells);
                const bool there = std::any_of(m_board.vias.begin(), m_board.vias.end(), [&](const core::Via& via) {
                    return via.net == net && via.position == at && core::viaOnLayer(m_board, via, above) && core::viaOnLayer(m_board, via, below);
                });
                if (!there) {
                    const auto [diameter, drilled] = m_board.viaSizeAt(net, at);
                    core::Via via{net, at, diameter, drilled};
                    // The shortest blind or buried via of the rules that joins both layers and has room
                    // there, else a through via.
                    const int cell = path[i] % m_cells;
                    int bestFirst = 0, bestLast = m_layers - 1;
                    for (const auto& [first, last] : m_spans) {
                        if (first > std::min(above, below) || last < std::max(above, below) || last - first >= bestLast - bestFirst) continue;
                        bool free = true;
                        for (int layer = first; layer <= last && free; ++layer) {
                            free = m_track[layer * m_cells + cell] <= kSoft && m_viaOn[static_cast<std::size_t>(layer) * m_cells + cell] <= kSoft;
                        }
                        if (free) bestFirst = first, bestLast = last;
                    }
                    if (bestFirst != 0 || bestLast != m_layers - 1) {
                        core::setViaLayers(m_board, via, bestFirst, bestLast);
                        core::sizeIfMicro(m_board, via);
                    }
                    m_board.vias.push_back(via);
                    m_madeVia.push_back(1);
                    // The next connection of this net keeps the wall between holes from this via too;
                    // the grids are built once for a net, before its first connection.
                    if (m_board.rules.holeToHole > 0) {
                        const double wall = static_cast<double>(m_board.rules.holeToHole);
                        const Shape hole = Shape::circle(core::toVec(at), static_cast<double>(drilled) / 2);
                        perVia(net, [&](double, double drill) {
                            mark(m_via.data(), hole, wall + drill + kSlack, kHard);
                            for (int layer = 0; !m_spans.empty() && layer < m_layers; ++layer) mark(&m_viaOn[static_cast<std::size_t>(layer) * m_cells], hole, wall + drill + kSlack, kHard);
                        });
                    }
                }
                start = i;
            }
        }
    }

    void truncate(std::size_t tracks, std::size_t vias) {
        m_board.tracks.resize(tracks);
        m_madeTrack.resize(tracks);
        m_board.vias.resize(vias);
        m_madeVia.resize(vias);
    }

    // Takes out everything this run routed for the net.
    void removeMade(int net) {
        std::size_t kept = 0;
        for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
            if (!(m_madeTrack[t] && m_board.tracks[t].net == net)) {
                m_board.tracks[kept] = m_board.tracks[t];
                m_madeTrack[kept++] = m_madeTrack[t];
            }
        }
        m_board.tracks.resize(kept);
        m_madeTrack.resize(kept);
        kept = 0;
        for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
            if (!(m_madeVia[v] && m_board.vias[v].net == net)) {
                m_board.vias[kept] = m_board.vias[v];
                m_madeVia[kept++] = m_madeVia[v];
            }
        }
        m_board.vias.resize(kept);
        m_madeVia.resize(kept);
    }

    // Routed nets whose copper is now too close to the copper just added for `net`.
    std::set<int> victimsOf(int net, std::size_t firstTrack, std::size_t firstVia) const {
        const std::vector<CopperItem> copper = core::collectCopper(m_board);
        std::vector<const CopperItem*> added;
        for (const CopperItem& item : copper) {
            if ((item.kind == CopperItem::Kind::Track && item.index >= static_cast<int>(firstTrack)) ||
                (item.kind == CopperItem::Kind::Via && item.index >= static_cast<int>(firstVia))) {
                added.push_back(&item);
            }
        }
        std::set<int> victims;
        for (const CopperItem& item : copper) {
            if (item.net == net || !isSoft(item) || victims.count(item.net)) {
                continue;
            }
            for (const CopperItem* fresh : added) {
                if (fresh->sharesLayer(item) &&
                    core::distance(fresh->shape, item.shape) < static_cast<double>(gapTo(net, item, item.layer)) + kSlack) {
                    victims.insert(item.net);
                    break;
                }
            }
        }
        return victims;
    }

    // ---- one net -----------------------------------------------------------

    // The conductors of a net as the board is now. Also refreshes m_copper.
    std::vector<Island> islandsOf(int net) {

        const core::Connectivity connectivity = core::findConnectivity(m_board, net);
        m_copper = connectivity.items;
        // The box around each piece, so that what is far from a short track is passed over at once.
        m_copperLow.resize(m_copper.size());
        m_copperHigh.resize(m_copper.size());
        m_zoneItems.clear();
        for (std::size_t i = 0; i < m_copper.size(); ++i) {
            if (m_copper[i].kind == CopperItem::Kind::Zone) m_zoneItems.push_back(i);
            m_copperLow[i] = m_copper[i].shape.min();
            m_copperHigh[i] = m_copper[i].shape.max();
        }
        // The pieces sorted into squares of the board, for the checks of short tracks, widened by the
        // widest clearance of the nets, of rules between nets and of areas with rules of their own.
        m_binned = 0;
        {
            const double reach = static_cast<double>(m_board.widestClearance()) + kSlack;
            m_binsAcross = std::max(1, static_cast<int>(std::ceil(static_cast<double>(m_width) * static_cast<double>(m_grid) / kBin)));
            m_binsDown = std::max(1, static_cast<int>(std::ceil(static_cast<double>(m_height) * static_cast<double>(m_grid) / kBin)));
            m_bins.assign(static_cast<std::size_t>(m_binsAcross) * m_binsDown, {});
            m_zoneBins.assign(m_bins.size(), {});
            for (std::size_t i = 0; i < m_copper.size(); ++i) {
                std::vector<std::vector<int>>& bins = m_copper[i].kind == CopperItem::Kind::Zone ? m_zoneBins : m_bins;
                const int x0 = binOf(m_copperLow[i].x - reach, m_originX, m_binsAcross), x1 = binOf(m_copperHigh[i].x + reach, m_originX, m_binsAcross);
                const int y0 = binOf(m_copperLow[i].y - reach, m_originY, m_binsDown), y1 = binOf(m_copperHigh[i].y + reach, m_originY, m_binsDown);
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) bins[static_cast<std::size_t>(y) * m_binsAcross + x].push_back(static_cast<int>(i));
                }
            }
            m_binned = m_copper.size();
        }
        std::map<int, Island> groups;
        for (std::size_t i = 0; i < m_copper.size(); ++i) {
            if (m_copper[i].net != net) {
                continue;
            }
            Island& island = groups[connectivity.group[i]];
            island.members.push_back(static_cast<int>(i));
            island.hasPad = island.hasPad || m_copper[i].kind == CopperItem::Kind::Pad;
            island.hasZone = island.hasZone || m_copper[i].kind == CopperItem::Kind::Zone;
        }
        std::vector<Island> islands;
        for (auto& [group, island] : groups) {
            island.points = attachPoints(island.members);
            islands.push_back(std::move(island));
        }
        return islands;
    }

    // Grid nodes on the poured copper of an island: a track may join it anywhere.
    void zoneSeeds(const Island& island, bool soft, std::vector<Seed>& seeds) const {
        const double g = static_cast<double>(m_grid);
        const std::uint8_t allowed = soft ? kSoft : kFree;
        std::vector<std::uint8_t> seen(static_cast<std::size_t>(m_cells) * m_layers, 0);
        for (int index : island.members) {
            const CopperItem& item = m_copper[index];
            if (item.kind != CopperItem::Kind::Zone) {
                continue;
            }
            const Shape& shape = item.shape;
            const int x0 = std::max(0, static_cast<int>(std::ceil((shape.min().x - static_cast<double>(m_originX)) / g)));
            const int x1 = std::min(m_width - 1, static_cast<int>(std::floor((shape.max().x - static_cast<double>(m_originX)) / g)));
            const int y0 = std::max(0, static_cast<int>(std::ceil((shape.min().y - static_cast<double>(m_originY)) / g)));
            const int y1 = std::min(m_height - 1, static_cast<int>(std::floor((shape.max().y - static_cast<double>(m_originY)) / g)));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const int node = item.layer * m_cells + y * m_width + x;
                    if (!seen[node] && m_track[node] <= allowed && core::distance({cellX(x), cellY(y)}, shape) <= 0) {
                        seen[node] = 1;
                        seeds.push_back({node, -1, 0});
                    }
                }
            }
        }
    }

    // Adds the island's attach points to m_attach and returns its seeds.
    std::vector<Seed> seedsOfIsland(int net, const Island& island, bool soft) {
        const int first = static_cast<int>(m_attach.size());
        m_attach.insert(m_attach.end(), island.points.begin(), island.points.end());
        std::vector<Seed> seeds = seedsOf(net, island.points, first, soft);
        if (island.hasZone) {
            zoneSeeds(island, soft, seeds);
        }
        return seeds;
    }

    // Searches from the sources to the targets and writes the copper.
    // Returns the path, empty when there is none.
    std::vector<int> connect(int net, const std::vector<Seed>& sources, const std::vector<Seed>& targets, bool soft) {
        const std::vector<int> path = search(sources, targets, soft);
        if (path.empty()) {
            return path;
        }
        // Cells where this net pushed through another: every net pays more to
        // use them from now on, so the nets settle on different ways.
        for (int node : path) {
            if (m_track[node] == kSoft) {
                m_history[node] = std::min(kHistoryMax, m_history[node] + kHistoryStep);
            }
        }
        // Short tracks from the attach points to the grid, then the path itself.
        const auto stub = [&](const std::vector<Seed>& seeds, int node) {
            const Seed* cheapest = nullptr;
            for (const Seed& seed : seeds) {
                if (seed.node == node && (!cheapest || seed.cost < cheapest->cost)) {
                    cheapest = &seed;
                }
            }
            if (cheapest && cheapest->attach >= 0) {
                // From the attach point to the grid at 45 or 90 degrees: a straight piece and a slanted
                // one, whichever order is clear; only when neither is, the short direct way.
                const Point from = m_attach[cheapest->attach].point, to = cellPoint(node % m_cells);
                const int layer = node / m_cells;
                const core::Coord dx = to.x - from.x, dy = to.y - from.y;
                const core::Coord slant = std::min(std::abs(dx), std::abs(dy));
                const core::Coord width = cheapest->neck ? neckWidth(net) : 0;  // 0 = the width of the net
                if (slant != 0 && std::abs(dx) != std::abs(dy)) {
                    const Point diagonal{dx < 0 ? -slant : slant, dy < 0 ? -slant : slant};
                    const Point straightFirst{to.x - diagonal.x, to.y - diagonal.y}, slantFirst{from.x + diagonal.x, from.y + diagonal.y};
                    for (const Point elbow : {straightFirst, slantFirst}) {
                        if (stubClear(net, layer, core::toVec(from), core::toVec(elbow), soft, width) && stubClear(net, layer, core::toVec(elbow), core::toVec(to), soft, width)) {
                            addTrack(net, layer, from, elbow, width);
                            addTrack(net, layer, elbow, to, width);
                            return;
                        }
                    }
                }
                addTrack(net, layer, from, to, width);
            }
        };
        stub(sources, path.front());
        stub(targets, path.back());
        emitPath(net, path);
        return path;
    }

    std::string unreachable(int net, const Island& island) const {
        const std::string name = island.points.empty() ? "the poured copper" : island.points.front().name;
        return name + " cannot be reached: there is no room for a " + widthText(net) +
               " track with the clearance rule";
    }

    // Joins the conductors of the net that hold a pad into one. With
    // `keepPartial` a pad that cannot be reached is skipped and the rest is
    // kept; without it a failure leaves the board as it was.
    bool routeNet(int net, bool soft, std::string& reason, bool keepPartial = false) {
        // First in a window around the pads of the net, then, if that does not do, on the whole board.
        if (routeNetIn(net, soft, reason, keepPartial, true)) return true;
        return m_windowFailed && routeNetIn(net, soft, reason, keepPartial, false);
    }

    bool routeNetIn(int net, bool soft, std::string& reason, bool keepPartial, bool inWindow) {
        m_windowFailed = false;
        std::vector<Island> islands = islandsOf(net);
        std::erase_if(islands, [&](const Island& island) {
            if (!island.hasPad || isWalledIn(net, island)) return true;
            return m_onlyPad && !island.hasZone && std::none_of(island.points.begin(), island.points.end(), [&](const Attach& attach) { return keyOf(attach) == *m_onlyPad; });
        });
        if (islands.size() < 2) {
            return true;
        }
        m_winX1 = -1;
        if (inWindow) {
            double lowX = 1e300, lowY = 1e300, highX = -1e300, highY = -1e300;
            for (const Island& island : islands) {
                for (const Attach& attach : island.points) {
                    lowX = std::min(lowX, static_cast<double>(attach.point.x)), highX = std::max(highX, static_cast<double>(attach.point.x));
                    lowY = std::min(lowY, static_cast<double>(attach.point.y)), highY = std::max(highY, static_cast<double>(attach.point.y));
                }
            }
            if (lowX <= highX) {
                // Room around the pads: 8 mm, or half the size of the net when that is more.
                const double margin = std::max(kWindowMargin, 0.5 * std::max(highX - lowX, highY - lowY));
                const double g = static_cast<double>(m_grid);
                m_winX0 = std::max(0, static_cast<int>(std::floor((lowX - margin - static_cast<double>(m_originX)) / g)));
                m_winY0 = std::max(0, static_cast<int>(std::floor((lowY - margin - static_cast<double>(m_originY)) / g)));
                m_winX1 = std::min(m_width - 1, static_cast<int>(std::ceil((highX + margin - static_cast<double>(m_originX)) / g)));
                m_winY1 = std::min(m_height - 1, static_cast<int>(std::ceil((highY + margin - static_cast<double>(m_originY)) / g)));
                if (m_winX0 == 0 && m_winY0 == 0 && m_winX1 == m_width - 1 && m_winY1 == m_height - 1) m_winX1 = -1;   // the whole board anyway
            }
        }
        struct Whole { int& x1; ~Whole() { x1 = -1; } } whole{m_winX1};
        const bool window = windowed();

        buildGrids(net);
        const std::size_t firstTrack = m_board.tracks.size();
        const std::size_t firstVia = m_board.vias.size();
        bool complete = true;

        // Grow from the largest conductor: with poured copper that is the pour.
        std::size_t largest = 0;
        for (std::size_t i = 1; i < islands.size(); ++i) {
            if (islands[i].members.size() > islands[largest].members.size()) {
                largest = i;
            }
        }
        std::swap(islands[0], islands[largest]);

        m_attach.clear();
        std::vector<Seed> tree = seedsOfIsland(net, islands.front(), soft);
        std::vector<Point> joined;
        for (const Attach& attach : islands.front().points) {
            joined.push_back(attach.point);
        }
        if (tree.empty()) {
            reason = unreachable(net, islands.front());
            m_windowFailed = window;
            return false;
        }
        islands.erase(islands.begin());

        while (!islands.empty()) {
            // Nearest island next.
            std::size_t nearest = 0;
            double best = 1e300;
            for (std::size_t i = 0; i < islands.size(); ++i) {
                for (const Attach& attach : islands[i].points) {
                    for (Point p : joined) {
                        const double d = std::hypot(static_cast<double>(attach.point.x - p.x),
                                                    static_cast<double>(attach.point.y - p.y));
                        if (d < best) {
                            best = d;
                            nearest = i;
                        }
                    }
                }
            }
            const Island island = islands[nearest];
            islands.erase(islands.begin() + static_cast<std::ptrdiff_t>(nearest));

            const std::vector<Seed> targets = seedsOfIsland(net, island, soft);
            std::vector<int> path;
            if (targets.empty()) {
                reason = unreachable(net, island);
            } else {
                path = connect(net, tree, targets, soft);
                if (path.empty()) {
                    reason = "no free path to " + (island.points.empty() ? std::string("the poured copper") : island.points.front().name);
                }
            }
            if (path.empty()) {
                if (window) {
                    // Perhaps only the window was too small: the caller tries the whole board.
                    truncate(firstTrack, firstVia);
                    m_windowFailed = true;
                    return false;
                }
                if (!keepPartial) {
                    truncate(firstTrack, firstVia);
                    return false;
                }
                complete = false;
                continue;
            }
            for (int node : path) {
                tree.push_back({node, -1, 0});
            }
            tree.insert(tree.end(), targets.begin(), targets.end());
            for (const Attach& attach : island.points) {
                joined.push_back(attach.point);
            }
        }
        return complete;
    }

    // ---- poured copper -------------------------------------------------------

    // Pours the copper, on each layer only when something on it has changed since: with several pours that is most of the
    // time a small job takes. The last few pours of a layer are kept, for tries that start from the same board.
    struct Poured {
        std::size_t key = 0;
        std::vector<std::pair<std::size_t, core::Zone>> zones;
    };
    std::map<int, std::deque<Poured>> m_pouredLayers;

    void pour(bool keepLoosePieces) {
        std::map<int, std::size_t> keys;
        for (const core::Zone& zone : m_board.zones) keys.try_emplace(zone.layer, 1469598103934665603ull);
        const auto mix = [](std::size_t& key, std::initializer_list<std::int64_t> values) {
            for (std::int64_t value : values) key = (key ^ static_cast<std::size_t>(value)) * 1099511628211ull;
        };
        for (auto& [layer, key] : keys) mix(key, {keepLoosePieces ? 1 : 2});
        for (const core::Track& t : m_board.tracks) {
            const auto on = keys.find(t.layer);
            if (on != keys.end()) mix(on->second, {t.a.x, t.a.y, t.b.x, t.b.y, t.width, t.bow, t.net});
        }
        for (const core::Via& v : m_board.vias) {
            const int first = core::viaFirstLayer(m_board, v), last = core::viaLastLayer(m_board, v);
            for (auto& [layer, key] : keys) {
                if (layer >= first && layer <= last) mix(key, {-1, v.position.x, v.position.y, v.diameter, v.drill, v.net});
            }
        }
        std::set<int> anew;
        for (const auto& [layer, key] : keys) {
            std::deque<Poured>& kept = m_pouredLayers[layer];
            const auto found = std::find_if(kept.begin(), kept.end(), [&, key = key](const Poured& one) { return one.key == key; });
            if (found == kept.end()) {
                anew.insert(layer);
                continue;
            }
            for (const auto& [index, zone] : found->zones) m_board.zones[index].fill = zone.fill, m_board.zones[index].filled = zone.filled;
        }
        if (anew.empty()) return;
        core::fillZones(m_board, keepLoosePieces, &anew);
        for (int layer : anew) {
            std::deque<Poured>& kept = m_pouredLayers[layer];
            if (kept.size() == kPoursKept) kept.pop_back();
            kept.push_front({keys[layer], {}});
            for (std::size_t i = 0; i < m_board.zones.size(); ++i) {
                if (m_board.zones[i].layer == layer) kept.front().zones.emplace_back(i, m_board.zones[i]);
            }
        }
    }
    void unpour() {
        core::clearZoneFills(m_board);
    }

    // Joins every pad of the net that is not on its poured copper to the
    // nearest copper of the net: usually a short track and a via into the pour.
    void joinPadsToPour(int net, std::string& reason) {
        const std::vector<Island> islands = islandsOf(net);
        if (std::none_of(islands.begin(), islands.end(), [](const Island& island) { return island.hasZone; })) {
            return;
        }
        // Every pad on the pour already: nothing to look for.
        if (std::none_of(islands.begin(), islands.end(), [](const Island& island) { return island.hasPad && !island.hasZone; })) return;
        buildGrids(net);
        m_attach.clear();
        std::vector<std::vector<Seed>> seeds;
        for (const Island& island : islands) {
            seeds.push_back(seedsOfIsland(net, island, false));
        }
        for (std::size_t i = 0; i < islands.size(); ++i) {
            if (!islands[i].hasPad || islands[i].hasZone) {
                continue;
            }
            if (seeds[i].empty()) {
                reason = unreachable(net, islands[i]);
                continue;
            }
            std::vector<Seed> targets;
            for (std::size_t j = 0; j < islands.size(); ++j) {
                if (j != i) {
                    targets.insert(targets.end(), seeds[j].begin(), seeds[j].end());
                }
            }
            if (connect(net, seeds[i], targets, false).empty()) {
                reason = "no free path from " + islands[i].points.front().name + " to the poured copper";
            }
        }
    }

    // Pours the zones and joins the pads of their nets to them. Where a pad
    // or a piece of the pour is walled in by signal tracks, the way is forced
    // through them and those signals are routed again around it.
    void routeZoneNets(std::map<int, std::string>& failed, Result& result) {
        if (m_zoneNets.empty()) {
            return;
        }
        // Stopped: the pours are poured again around what is routed, and nothing more is joined to them.
        if (result.stopped) {
            pour(false);
            return;
        }
        // The connections still open when the copper is poured around what is there: of all nets, and of the signals.
        const auto openWhenPoured = [&] {
            pour(true);
            std::pair<std::size_t, std::size_t> open{0, 0};
            for (const core::Airwire& wire : core::findAirwires(m_board)) ++open.first, open.second += !m_zoneNets.count(wire.net);
            return open;
        };
        for (int pass = 0; pass < 4; ++pass) {
            bool added = false;
            bool rerouted = false;
            int asked = 0;
            for (int net : m_zoneNets) {
                // The window may stop it here too: joining the pours takes a while on a large board.
                if (!progressSays(asked++, static_cast<int>(m_zoneNets.size()))) {
                    result.stopped = true;
                    pour(false);
                    return;
                }
                // Pour with the loose pieces kept: they are what the pads join to.
                pour(true);
                const std::size_t tracks = m_board.tracks.size();
                const std::size_t vias = m_board.vias.size();
                std::string reason;
                joinPadsToPour(net, reason);
                bool complete = routeNet(net, false, reason, true);
                // Forced through signals, which are routed again at once. Should that leave no fewer connections open
                // than before, the board goes back as it was.
                const auto force = [&](bool hold) {
                    const std::vector<core::Track> savedTracks = m_board.tracks;
                    const std::vector<core::Via> savedVias = m_board.vias;
                    const std::vector<char> savedMadeTracks = m_madeTrack, savedMadeVias = m_madeVia;
                    const std::map<int, std::string> savedFailed = failed;
                    const auto openBefore = openWhenPoured();
                    const std::size_t firstTrack = m_board.tracks.size();
                    const std::size_t firstVia = m_board.vias.size();
                    std::string softReason;
                    const bool joined = routeNet(net, true, softReason, true);
                    if (!joined) reason = softReason;
                    std::deque<int> pushed;
                    for (int victim : victimsOf(net, firstTrack, firstVia)) {
                        removeMade(victim);
                        ++result.ripups;
                        pushed.push_back(victim);
                    }
                    const std::size_t pushedCount = pushed.size();
                    if (pushedCount == 0) return joined;
                    unpour();
                    const int budget = m_budget;
                    m_budget = std::min(m_budget, result.ripups + 5 * static_cast<int>(pushed.size()) + 10);
                    m_holdPours = hold;
                    if (m_options.negotiateRounds > 0) pushed = negotiate({pushed.begin(), pushed.end()}, failed, result, kSoftPenalty);
                    routeQueue(pushed, failed, result);
                    routePartly(failed);
                    m_holdPours = false;
                    m_budget = budget;
                    const auto openAfter = openWhenPoured();
                    if (openAfter.first >= openBefore.first) {
                        m_board.tracks = savedTracks;
                        m_board.vias = savedVias;
                        m_madeTrack = savedMadeTracks;
                        m_madeVia = savedMadeVias;
                        failed = savedFailed;
                        return false;
                    }
                    rerouted = true;
                    return joined;
                };
                if (!m_more && !complete && result.ripups < m_budget && !result.stopped) {
                    const std::size_t before = m_board.tracks.size() + m_board.vias.size();
                    complete = force(true) || force(false);
                    if (!complete && before == m_board.tracks.size() + m_board.vias.size()) {
                        // Not all of them at once: one after the other, as many as there is room for.
                        pour(true);
                        std::vector<Attach> left;
                        for (const Island& island : islandsOf(net)) {
                            if (!island.hasPad || island.hasZone || isWalledIn(net, island)) continue;
                            const auto pad = std::find_if(island.points.begin(), island.points.end(), [](const Attach& attach) { return attach.isPad; });
                            if (pad != island.points.end()) left.push_back(*pad);
                        }
                        if (left.size() > 1) {
                            complete = true;
                            for (const Attach& pad : left) {
                                if (result.stopped || result.ripups >= m_budget) { complete = false; break; }
                                m_onlyPad = keyOf(pad);
                                pour(true);
                                if (!force(true) && !force(false)) complete = false;
                                m_onlyPad.reset();
                            }
                        }
                    }
                }
                if (complete) {
                    failed.erase(net);
                } else {
                    failed[net] = reason;
                }
                added = added || tracks != m_board.tracks.size() || vias != m_board.vias.size();
            }
            unpour();
            pour(false);
            if (!added && !rerouted) {
                break;
            }
        }
    }

    bool m_more = false;       // run looks for what an earlier one left open
    std::set<int> m_touched;   // nets improve took out and routed again

    // Connections open with the copper poured around what is there, by net.
    std::map<int, int> openPoured() {
        if (!m_board.zones.empty()) pour(true);
        std::map<int, int> open;
        for (const core::Airwire& wire : core::findAirwires(m_board)) ++open[wire.net];
        return open;
    }
    static int sumOf(const std::map<int, int>& open) {
        return std::accumulate(open.begin(), open.end(), 0, [](int sum, const auto& entry) { return sum + entry.second; });
    }

    // What is still open is forced through, one net at a time. The nets in its way are taken out and routed again; when
    // that leaves more open than before, the board goes back as it was. As many open as before is taken too: from the
    // other board the next one may find a way. Always kTogether tries start from the same board, on as many threads as
    // the computer has, and the best of them counts: what comes out does not depend on how many threads there are.
    struct Attempt {
        int net = 0, variant = 0;
        bool changed = false;   // copper was laid
        int open = std::numeric_limits<int>::max();
        std::map<int, int> openNets;
        std::vector<core::Track> tracks;
        std::vector<core::Via> vias;
        std::vector<char> madeTrack, madeVia;
        std::map<int, std::string> failed;
        std::set<int> touched;
        int ripups = 0;
    };

    void improve(std::map<int, std::string>& failed, Result& result) {
        std::map<int, int> open = openPoured();
        int count = sumOf(open);
        unpour();
        if (count == 0 || m_options.maxRipups == 0) return;
        // Only the nets asked for, and those taken out for them.
        const std::set<int> asked(m_options.nets.begin(), m_options.nets.end());
        const auto wanted = [&](int net) { return asked.empty() || asked.count(net) || m_touched.count(net); };
        std::map<int, int> tries;
        std::set<int> hopeless;   // nothing can be laid for it on the board as it is
        std::atomic<bool> stop{false};
        Options quiet = m_options;
        quiet.progress = [&stop](int, int) { return !stop; };
        struct Worker {
            Board board;
            std::optional<Router> router;
        };
        const double bytes = 48.0 * m_cells * m_layers;   // what the search keeps for each node, about
        const int threads = std::clamp(static_cast<int>(std::min<double>(kTogether, 1.5e9 / bytes)), 1, std::max(1, static_cast<int>(std::thread::hardware_concurrency())));
        std::vector<Worker> workers(static_cast<std::size_t>(threads));
        const auto worse = [](const Attempt& a, const Attempt& b) { return a.open > b.open || (a.open == b.open && !a.changed && b.changed); };
        // On a finer grid a try takes longer and is worth less: the coarser one had its turn.
        const int most = static_cast<int>(kImproveMost * std::min(1.0, static_cast<double>(m_grid) / static_cast<double>(core::fromMm(0.1))));
        int sinceBetter = 0;
        while (count > 0) {
            if (sinceBetter >= std::clamp(kImproveTries * static_cast<int>(open.size()), 2 * kTogether, std::max(2 * kTogether, most))) break;
            // The nets tried the fewest times, each time in another manner.
            std::vector<Attempt> attempts;
            while (static_cast<int>(attempts.size()) < kTogether) {
                int net = 0;
                for (const auto& [candidate, wires] : open) {
                    if (wanted(candidate) && !hopeless.count(candidate) && (net == 0 || tries[candidate] < tries[net])) net = candidate;
                }
                if (net == 0) break;
                attempts.emplace_back();
                attempts.back().net = net;
                attempts.back().variant = tries[net]++;
            }
            if (attempts.empty()) break;
            sinceBetter += static_cast<int>(attempts.size());

            std::atomic<std::size_t> next{0};
            std::vector<std::future<void>> running;
            for (Worker& worker : workers) {
                running.push_back(std::async(std::launch::async, [&, this] {
                    for (std::size_t i = next++; i < attempts.size() && !stop; i = next++) {
                        worker.board.tracks = m_board.tracks, worker.board.vias = m_board.vias;
                        if (!worker.router) {
                            worker.board = m_board;
                            worker.router.emplace(worker.board, quiet);
                        }
                        Router& router = *worker.router;
                        router.unpour();
                        router.setMade(made());
                        router.m_history = m_history;
                        router.m_connections = m_connections;
                        router.m_walledIn = m_walledIn;
                        router.m_total = m_total;
                        router.attempt(attempts[i], failed);
                    }
                }));
            }
            for (std::future<void>& one : running) {
                while (one.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
                    if (!progressSays(std::max(0, m_total - static_cast<int>(open.size())), m_total)) stop = true;
                }
            }
            for (std::future<void>& one : running) one.get();
            if (stop || m_stopped) {
                result.stopped = true;
                break;
            }
            Attempt& best = *std::min_element(attempts.begin(), attempts.end(), [&](const Attempt& a, const Attempt& b) { return worse(b, a); });
            for (const Attempt& one : attempts) {
                result.ripups += one.ripups;
                if (!one.changed) hopeless.insert(one.net);
            }
            if (!best.changed || best.open > count) continue;
            m_board.tracks = std::move(best.tracks), m_board.vias = std::move(best.vias);
            m_madeTrack = std::move(best.madeTrack), m_madeVia = std::move(best.madeVia);
            failed = std::move(best.failed);
            m_touched.insert(best.touched.begin(), best.touched.end());
            open = std::move(best.openNets);
            hopeless.clear();
            if (best.open < count) sinceBetter = 0;
            count = best.open;
        }
    }

    // The first of the tracks and vias at the end of the lists that are of this net.
    std::pair<std::size_t, std::size_t> lastLaid(int net) const {
        std::size_t track = m_board.tracks.size(), via = m_board.vias.size();
        while (track > 0 && m_board.tracks[track - 1].net == net) --track;
        while (via > 0 && m_board.vias[via - 1].net == net) --via;
        return {track, via};
    }

    // Takes out the tracks and vias of other nets that stand too close to what was just laid for `net`, and what of them
    // then ends on nothing. The rest of these nets stays. Returns which nets they are.
    std::set<int> takeOutPieces(int net, std::size_t firstTrack, std::size_t firstVia) {
        std::set<int> nets;
        std::vector<CopperItem> copper = core::collectCopper(m_board);
        std::vector<CopperItem> fresh;
        for (const CopperItem& item : copper) {
            if ((item.kind == CopperItem::Kind::Track && item.index >= static_cast<int>(firstTrack)) || (item.kind == CopperItem::Kind::Via && item.index >= static_cast<int>(firstVia))) fresh.push_back(item);
        }
        std::vector<char> tracks(m_board.tracks.size(), 0), vias(m_board.vias.size(), 0);
        const auto goes = [&](const CopperItem& item) -> char& { return (item.kind == CopperItem::Kind::Track ? tracks : vias)[static_cast<std::size_t>(item.index)]; };
        for (const CopperItem& item : copper) {
            if (item.net == net || !isSoft(item)) continue;
            if (std::none_of(fresh.begin(), fresh.end(), [&](const CopperItem& other) {
                    return other.sharesLayer(item) && core::distance(other.shape, item.shape) < static_cast<double>(gapTo(net, item, item.layer)) + kSlack;
                })) continue;
            goes(item) = 1;
            nets.insert(item.net);
        }
        std::erase_if(copper, [&](const CopperItem& item) { return !nets.count(item.net); });
        for (bool more = true; more;) {
            more = false;
            const auto stays = [&](const CopperItem& item) { return (item.kind != CopperItem::Kind::Track && item.kind != CopperItem::Kind::Via) || !goes(item); };
            for (const CopperItem& item : copper) {
                if (!isSoft(item) || goes(item)) continue;
                const auto others = [&](const Shape& tip, int layer) {
                    return std::count_if(copper.begin(), copper.end(), [&](const CopperItem& other) {
                        return &other != &item && other.net == item.net && stays(other) && (layer < 0 ? other.sharesLayer(item) : other.onLayer(layer)) && core::distance(tip, other.shape) <= 1000.0;
                    });
                };
                bool loose = false;
                if (item.kind == CopperItem::Kind::Track) {
                    const core::Track& track = m_board.tracks[static_cast<std::size_t>(item.index)];
                    loose = others(Shape::circle(core::toVec(track.a), 0), track.layer) == 0 || others(Shape::circle(core::toVec(track.b), 0), track.layer) == 0;
                } else {
                    loose = others(item.shape, -1) < 2;
                }
                if (loose) goes(item) = 1, more = true;
            }
        }
        const auto keep = [](auto& list, std::vector<char>& made, const std::vector<char>& out) {
            std::size_t kept = 0;
            for (std::size_t i = 0; i < list.size(); ++i) {
                if (!out[i]) list[kept] = list[i], made[kept++] = made[i];
            }
            list.resize(kept), made.resize(kept);
        };
        keep(m_board.tracks, m_madeTrack, tracks);
        keep(m_board.vias, m_madeVia, vias);
        return nets;
    }

    // One such try on the board this router has.
    void attempt(Attempt& it, const std::map<int, std::string>& failedBefore) {
        const int net = it.net;
        const bool zone = m_zoneNets.count(net) > 0;
        Result result;
        std::map<int, std::string> failed = failedBefore;
        m_touched.clear();
        if (zone) pour(true);
        const std::size_t before = m_board.tracks.size() + m_board.vias.size();
        std::string reason;
        constexpr std::array<float, 3> prices{1.0f, 0.3f, 3.0f};
        m_softPenalty = kSoftPenalty * prices[static_cast<std::size_t>(it.variant / 2 % 3)];
        const std::size_t firstTrack = m_board.tracks.size(), firstVia = m_board.vias.size();
        m_throughPours = it.variant % 2 == 1;
        routeNet(net, true, reason, true);
        it.changed = m_board.tracks.size() + m_board.vias.size() > before;
        if (!it.changed && !m_throughPours) {
            m_throughPours = true;
            routeNet(net, true, reason, true);
            it.changed = m_board.tracks.size() + m_board.vias.size() > before;
        }
        if (m_throughPours && it.changed) clearStubs(net, firstTrack, firstVia);
        m_throughPours = false;
        m_softPenalty = kSoftPenalty;
        if (!it.changed || m_stopped) return;
        const auto [newTrack, newVia] = lastLaid(net);
        std::deque<int> pushed;
        const auto push = [&](const std::set<int>& victims) {
            for (int victim : victims) {
                ++result.ripups;
                m_touched.insert(victim);
                if (std::find(pushed.begin(), pushed.end(), victim) == pushed.end()) pushed.push_back(victim);
            }
        };
        push(takeOutPieces(net, newTrack, newVia));
        unpour();
        // Only the pieces in the way were taken out, so each of these nets lacks a connection or two. One that finds no
        // free way goes through others in turn.
        const int most = 8 + 6 * static_cast<int>(pushed.size());
        while (!pushed.empty() && !m_stopped) {
            const int victim = pushed.front();
            pushed.pop_front();
            if (routeNet(victim, false, reason, true)) {
                failed.erase(victim);
                continue;
            }
            failed[victim] = reason;
            if (result.ripups >= most) continue;
            const std::size_t tracks = m_board.tracks.size(), vias = m_board.vias.size();
            routeNet(victim, true, reason, true);
            if (m_board.tracks.size() + m_board.vias.size() == tracks + vias) continue;
            push(takeOutPieces(victim, tracks, vias));
        }
        routePartly(failed);
        for (int plane : m_zoneNets) {
            pour(true);
            std::string ignored;
            joinPadsToPour(plane, ignored);
            routeNet(plane, false, ignored, true);
        }
        if (m_stopped) return;
        it.openNets = openPoured();
        it.open = sumOf(it.openNets);
        unpour();
        for (const auto& [other, wires] : it.openNets) {
            if (failed.count(other)) continue;
            const auto walled = m_walledIn.find(other);
            failed[other] = walled != m_walledIn.end() ? walled->second.reason : "no free path was found";
        }
        std::erase_if(failed, [&](const auto& entry) { return !it.openNets.count(entry.first); });
        it.tracks = m_board.tracks, it.vias = m_board.vias;
        std::tie(it.madeTrack, it.madeVia) = made();
        it.failed = std::move(failed);
        it.touched = m_touched;
        it.ripups = result.ripups;
    }

    // ---- tidying up -----------------------------------------------------------

    // Length of the copper this run made for the net, a via counted as its cost.
    double costOf(int net) const {
        double cost = 0;
        for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
            if (m_madeTrack[t] && m_board.tracks[t].net == net) {
                cost += std::hypot(static_cast<double>(m_board.tracks[t].a.x - m_board.tracks[t].b.x),
                                   static_cast<double>(m_board.tracks[t].a.y - m_board.tracks[t].b.y)) / 1e6;
            }
        }
        for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
            if (m_madeVia[v] && m_board.vias[v].net == net) {
                cost += m_options.viaCostMm;
            }
        }
        return cost;
    }

    // Routes every finished net once more with all the others in place. Nets
    // routed early went around nets that have since moved; now they take the
    // shorter way. A net keeps its old copper unless the new one is better.
    // ---- smoothing ------------------------------------------------------------

    // True when a straight piece of track keeps every rule stubClear checks and stays out of poured copper.
    bool pieceClear(int net, int layer, Vec2 a, Vec2 b, core::Coord width) const {
        if (!stubClear(net, layer, a, b, false, width)) return false;
        if (!m_areaWidths.empty()) {
            // A track moved to a shorter way does not run into an area that asks for another width.
            const auto rounded = [](Vec2 p) { return Point{static_cast<core::Coord>(std::llround(p.x)), static_cast<core::Coord>(std::llround(p.y))}; };
            for (const core::Track& piece : core::trackPieces(m_board, net, layer, rounded(a), rounded(b), width)) {
                if (piece.width != width) return false;
            }
        }
        const double half = static_cast<double>(width) / 2;
        // Not into the poured copper of another net as it lies now: a pour cut apart could leave its pads
        // without a way to each other. Where the old tracks were, the pour is poured again.
        if (m_copperLow.size() == m_copper.size()) {
            const Shape piece = Shape::capsule(a, b, half);
            const double lowX = std::min(a.x, b.x) - half, highX = std::max(a.x, b.x) + half, lowY = std::min(a.y, b.y) - half, highY = std::max(a.y, b.y) + half;
            const auto inPour = [&](std::size_t i) {
                const CopperItem& item = m_copper[i];
                if (item.net == net || !item.onLayer(layer)) return false;
                const double gap = static_cast<double>(gapTo(net, item, layer)) + kSlack;
                if (m_copperLow[i].x > highX + gap || m_copperHigh[i].x < lowX - gap || m_copperLow[i].y > highY + gap || m_copperHigh[i].y < lowY - gap) return false;
                return core::distance(piece, item.shape) < gap;
            };
            if (m_binned == m_copper.size() && m_binsAcross > 0) {
                const int x0 = binOf(lowX, m_originX, m_binsAcross), x1 = binOf(highX, m_originX, m_binsAcross);
                const int y0 = binOf(lowY, m_originY, m_binsDown), y1 = binOf(highY, m_originY, m_binsDown);
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        for (int i : m_zoneBins[static_cast<std::size_t>(y) * m_binsAcross + x]) {
                            if (inPour(static_cast<std::size_t>(i))) return false;
                        }
                    }
                }
            } else {
                for (const std::size_t i : m_zoneItems) {
                    if (inPour(i)) return false;
                }
            }
        }
        return true;
    }

    // Straightens the tracks the run laid: a path on the grid goes in steps of 45 degrees from cell to
    // cell, and where it had to wind round something it keeps little jogs and stairs once that is
    // behind it. Each run of tracks of one width on one layer, with nothing else of the net at its
    // corners, is laid again from corner to corner the shortest way at 0, 45 and 90 degrees - straight,
    // or with one bend - wherever that keeps the rules. It is never longer than before.
public:
    // Straightens the given tracks of the board (straighten()): they are taken as the router's own.
    int straightenTracks(const std::vector<std::size_t>& tracks, int* viasMoved) {
        std::set<int> nets;
        for (std::size_t t : tracks) {
            if (t < m_madeTrack.size()) {
                m_madeTrack[t] = 1;
                nets.insert(m_board.tracks[t].net);
            }
        }
        const std::size_t before = m_board.tracks.size();
        for (int net : nets) {
            islandsOf(net);
            smoothNet(net);
            const int slid = slideVias(net);
            if (viasMoved) *viasMoved += slid;
        }
        return static_cast<int>(before) - static_cast<int>(m_board.tracks.size());
    }

private:
    // True when a track changed.
    bool smooth(const std::vector<int>& nets, const std::map<int, std::string>& failed) {
        bool changed = false;
        for (int net : nets) {
            if (failed.count(net)) continue;
            bool any = false;
            for (std::size_t t = 0; t < m_board.tracks.size() && !any; ++t) any = m_madeTrack[t] && m_board.tracks[t].net == net;
            if (!any) continue;
            islandsOf(net);   // the copper as it is now, for the checks
            changed = smoothNet(net) || changed;
            changed = slideVias(net) > 0 || changed;
        }
        return changed;
    }

    // Moves the vias of a net that only join two of its tracks to where the way through them is shorter: the
    // tracks on both sides are laid anew at 0, 45 and 90 degrees from their next corners to the new place. A
    // via that is locked, on a pad, on poured copper of its net or with a branch on it stays, and so do those
    // of differential pairs and length groups. Returns how many were moved.
    int slideVias(int net) {
        if (!m_heldNets) {
            m_heldNets.emplace();
            for (const core::Zone& zone : m_board.zones) m_heldNets->insert(zone.net);
            for (const Board::LengthGroup& group : m_board.lengthGroups) {
                for (int held : core::lengthGroupNets(m_board, group)) m_heldNets->insert(held);
            }
            for (const core::DiffPair& pair : core::findDiffPairs(m_board)) m_heldNets->insert(pair.positive), m_heldNets->insert(pair.negative);
        }
        if (m_heldNets->count(net)) return 0;
        std::set<std::size_t> movedVias;
        for (int round = 0; round < 8; ++round) {
            bool any = false;
            for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
                if (m_board.vias[v].net != net || !slideVia(v)) continue;
                any = true;
                movedVias.insert(v);
                islandsOf(net);
            }
            if (!any) break;
            if (smoothNet(net)) islandsOf(net);   // the runs meet the via elsewhere now: what they left is tidied
        }
        return static_cast<int>(movedVias.size());
    }

    static double lengthOf(const std::vector<Point>& points) {
        double sum = 0;
        for (std::size_t k = 1; k < points.size(); ++k) sum += std::hypot(static_cast<double>(points[k].x - points[k - 1].x), static_cast<double>(points[k].y - points[k - 1].y));
        return sum;
    }

    // The ways from a to b at 0, 45 and 90 degrees: straight, or with one bend, each way round.
    static std::vector<std::vector<Point>> waysBetween(Point a, Point b) {
        const Coord dx = b.x - a.x, dy = b.y - a.y, slant = std::min(std::abs(dx), std::abs(dy));
        if (a == b) return {{a}};
        if (dx == 0 || dy == 0 || std::abs(dx) == std::abs(dy)) return {{a, b}};
        const Point diagonal{dx < 0 ? -slant : slant, dy < 0 ? -slant : slant};
        return {{a, {a.x + diagonal.x, a.y + diagonal.y}, b}, {a, {b.x - diagonal.x, b.y - diagonal.y}, b}};
    }

    bool viaRoomAt(std::size_t index, Point at) const {
        const core::Via& via = m_board.vias[index];
        if (!m_areaVias.empty() && m_board.viaSizeAt(via.net, at) != m_board.viaSizeAt(via.net, via.position)) return false;   // another size is asked there
        const core::Coord diameter = via.diameter > 0 ? via.diameter : m_board.viaDiameterOf(via.net);
        const core::Coord drill = via.drill > 0 ? via.drill : m_board.viaDrillOf(via.net);
        for (int layer = 0; layer < m_layers; ++layer) {
            if (core::viaOnLayer(m_board, via, layer) && !pieceClear(via.net, layer, core::toVec(at), core::toVec(at), via.sizes.empty() ? diameter : std::max(core::viaDiameterOn(m_board, via, layer), drill))) return false;
        }
        const Shape ring = Shape::circle(core::toVec(at), static_cast<double>(diameter) / 2);
        for (const core::Keepout& keepout : m_board.keepouts) {
            if (!keepout.keepsVias() || keepout.outline.size() < 3 || (keepout.layer >= 0 && !core::viaOnLayer(m_board, via, keepout.layer))) continue;
            if (core::insidePolygon(core::toVec(at), keepout.outline)) return false;
            for (std::size_t i = 0; i < keepout.outline.size(); ++i) {
                if (core::distance(ring, Shape::capsule(core::toVec(keepout.outline[i]), core::toVec(keepout.outline[(i + 1) % keepout.outline.size()]), 0)) < kSlack) return false;
            }
        }
        // The wall between holes, to those of its own net too; not into a pad of its own net either.
        const Shape hole = Shape::circle(core::toVec(at), static_cast<double>(drill) / 2);
        const double wall = static_cast<double>(m_board.rules.holeToHole) + kSlack;
        for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
            const core::Via& other = m_board.vias[v];
            const double half = static_cast<double>(other.drill > 0 ? other.drill : m_board.viaDrillOf(other.net)) / 2;
            if (v != index && core::distance(hole, Shape::circle(core::toVec(other.position), half)) < wall) return false;
        }
        for (const core::Footprint& footprint : m_board.footprints) {
            for (const core::Pad& pad : footprint.pads) {
                if (pad.drill > 0) {
                    const core::PadHole bored = core::padHole(footprint, pad);
                    if (core::distance(hole, Shape::capsule(core::toVec(bored.a), core::toVec(bored.b), static_cast<double>(bored.width) / 2)) < wall) return false;
                }
                if (pad.net == via.net && core::distance(ring, core::padShape(footprint, pad)) <= 0) return false;
            }
        }
        return true;
    }

    // One via: from the next corners on both sides (up to four along each run), the shortest way through a new place.
    bool slideVia(std::size_t index) {
        const core::Via via = m_board.vias[index];
        if (via.locked) return false;
        for (const CopperItem& item : m_copper) {
            if (item.net == via.net && item.kind == CopperItem::Kind::Pad && core::distance(Shape::circle(core::toVec(via.position), 0), item.shape) <= 1.0) return false;
        }
        const auto meeting = [&](int layer, Point p) {
            std::vector<std::size_t> found;
            for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
                const core::Track& track = m_board.tracks[t];
                if (track.net == via.net && (layer < 0 || track.layer == layer) && core::trackDistance(core::toVec(p), track) <= 1.0) found.push_back(t);
            }
            return found;
        };
        const auto movable = [&](std::size_t t) {
            const core::Track& track = m_board.tracks[t];
            return m_madeTrack[t] && track.bow == 0 && !track.locked && !track.teardrop;
        };
        const auto endsAt = [&](std::size_t t, Point p) { return m_board.tracks[t].a == p || m_board.tracks[t].b == p; };
        const std::vector<std::size_t> here = meeting(-1, via.position);
        if (here.size() != 2 || m_board.tracks[here[0]].layer == m_board.tracks[here[1]].layer) return false;
        // The run on each side, corner by corner away from the via.
        struct Side {
            int layer = 0;
            core::Coord width = 0;
            std::vector<std::size_t> run;
            std::vector<Point> corners;
        };
        Side sides[2];
        for (int s = 0; s < 2; ++s) {
            std::size_t track = here[static_cast<std::size_t>(s)];
            if (!movable(track) || !endsAt(track, via.position)) return false;
            Side& side = sides[s];
            side.layer = m_board.tracks[track].layer;
            side.width = m_board.tracks[track].width;
            Point from = via.position;
            while (side.run.size() < 4) {
                const core::Track& piece = m_board.tracks[track];
                const Point far = piece.a == from ? piece.b : piece.a;
                side.run.push_back(track);
                side.corners.push_back(far);
                const std::vector<std::size_t> next = meeting(side.layer, far);
                if (next.size() != 2) break;
                const std::size_t on = next[0] == track ? next[1] : next[0];
                const bool plain = movable(on) && endsAt(on, far) && m_board.tracks[on].width == side.width &&
                                   std::none_of(m_board.vias.begin(), m_board.vias.end(), [&](const core::Via& other) {
                                       return other.net == via.net && std::hypot(static_cast<double>(other.position.x - far.x), static_cast<double>(other.position.y - far.y)) <= 1.0;
                                   }) &&
                                   std::none_of(m_copper.begin(), m_copper.end(), [&](const CopperItem& item) {
                                       return item.net == via.net && item.kind == CopperItem::Kind::Pad && item.onLayer(side.layer) &&
                                              core::distance(Shape::circle(core::toVec(far), 0), item.shape) <= 1.0;
                                   });
                if (!plain || std::find(side.run.begin(), side.run.end(), on) != side.run.end()) break;
                from = far;
                track = on;
            }
        }
        const auto wayClear = [&](const Side& side, const std::vector<Point>& way) {
            for (std::size_t k = 1; k < way.size(); ++k) {
                if (!(way[k] == way[k - 1]) && !pieceClear(via.net, side.layer, core::toVec(way[k - 1]), core::toVec(way[k]), side.width)) return false;
            }
            return true;
        };
        const auto reachOf = [&](const Side& side, std::size_t count) {
            std::vector<Point> old{via.position};
            old.insert(old.end(), side.corners.begin(), side.corners.begin() + static_cast<std::ptrdiff_t>(count));
            return lengthOf(old);
        };
        // From the farthest corners inwards; the first pair of corners that gives a shorter way is taken.
        for (std::size_t sum = sides[0].corners.size() + sides[1].corners.size(); sum >= 2; --sum) {
            for (std::size_t i = std::min(sides[0].corners.size(), sum - 1); i >= 1 && sum - i <= sides[1].corners.size(); --i) {
                const std::size_t j = sum - i;
                const Point a = sides[0].corners[i - 1], b = sides[1].corners[j - 1];
                const double was = reachOf(sides[0], i) + reachOf(sides[1], j);
                // Places for the via: along the shortest ways between the corners, and (from the farthest corners)
                // on a coarse lattice around them, for where the shortest way is taken. The shortest first, of
                // equal ones the nearest to where the via was.
                struct Place {
                    double length, away;
                    Point at;
                };
                std::vector<Place> places;
                const auto offer = [&](Point at) {
                    const double now = lengthOf(waysBetween(a, at).front()) + lengthOf(waysBetween(at, b).front());
                    if (now > was - 50'000 || at == a || at == b) return;   // for less than 0.05 mm no via is moved
                    places.push_back({std::round(now / 1000), std::hypot(static_cast<double>(at.x - via.position.x), static_cast<double>(at.y - via.position.y)), at});
                };
                for (const std::vector<Point>& way : waysBetween(a, b)) {
                    for (std::size_t k = 1; k < way.size(); ++k) {
                        const Coord dx = way[k].x - way[k - 1].x, dy = way[k].y - way[k - 1].y;
                        for (int step = 0; step <= 16; ++step) {
                            // Whole steps of the longer side, so that a slanted piece stays at 45 degrees.
                            const Coord far = std::max(std::abs(dx), std::abs(dy)) * step / 16;
                            offer({way[k - 1].x + (dx > 0 ? far : dx < 0 ? -far : 0), way[k - 1].y + (dy > 0 ? far : dy < 0 ? -far : 0)});
                        }
                    }
                }
                if (i == sides[0].corners.size() && j == sides[1].corners.size()) {
                    const Coord lowX = std::min({a.x, b.x, via.position.x}), highX = std::max({a.x, b.x, via.position.x});
                    const Coord lowY = std::min({a.y, b.y, via.position.y}), highY = std::max({a.y, b.y, via.position.y});
                    const Coord step = std::max<Coord>(core::fromMm(0.1), std::max(highX - lowX, highY - lowY) / 16 / 50'000 * 50'000);
                    for (Coord y = lowY; y <= highY; y += step) {
                        for (Coord x = lowX; x <= highX; x += step) offer({x, y});
                    }
                }
                std::sort(places.begin(), places.end(), [](const Place& x, const Place& y) { return x.length != y.length ? x.length < y.length : x.away < y.away; });
                // On a full board most places have no room, and there are thousands of vias: of many places every
                // few along the list are tried.
                const std::size_t stride = std::max<std::size_t>(1, places.size() / 80);
                for (std::size_t p = 0; p < places.size(); p += stride) {
                    const Place& place = places[p];
                    const Point at = place.at;
                    std::vector<Point> first, second;
                    for (const std::vector<Point>& way : waysBetween(a, at)) {
                        if (first.empty() && wayClear(sides[0], way)) first = way;
                    }
                    if (first.empty()) continue;
                    for (const std::vector<Point>& way : waysBetween(b, at)) {
                        if (second.empty() && wayClear(sides[1], way)) second = way;
                    }
                    if (second.empty() || !viaRoomAt(index, at)) continue;
                    {
                        // Laid: the old pieces go, the new ones come at the end; group and number stay with the first.
                        m_board.vias[index].position = at;
                        std::vector<std::size_t> drop;
                        std::vector<core::Track> laid;
                        for (int s = 0; s < 2; ++s) {
                            const std::vector<Point>& points = s == 0 ? first : second;
                            const std::size_t count = s == 0 ? i : j;
                            drop.insert(drop.end(), sides[s].run.begin(), sides[s].run.begin() + static_cast<std::ptrdiff_t>(count));
                            core::Track piece = m_board.tracks[sides[s].run[count - 1]];
                            for (std::size_t k = 1; k < points.size(); ++k) {
                                if (points[k] == points[k - 1]) continue;
                                piece.a = points[k - 1];
                                piece.b = points[k];
                                laid.push_back(piece);
                                piece.id = 0;
                            }
                        }
                        std::sort(drop.begin(), drop.end());
                        for (std::size_t k = drop.size(); k-- > 0;) {
                            m_board.tracks.erase(m_board.tracks.begin() + static_cast<std::ptrdiff_t>(drop[k]));
                            m_madeTrack.erase(m_madeTrack.begin() + static_cast<std::ptrdiff_t>(drop[k]));
                        }
                        for (const core::Track& piece : laid) {
                            m_board.tracks.push_back(piece);
                            m_madeTrack.push_back(1);
                        }
                        return true;
                    }
                }
            }
        }
        return false;
    }

    bool smoothNet(int net) {
        // Points where something else of the net is: pads, vias, tracks of other widths or not made here.
        std::map<std::pair<int, std::pair<Coord, Coord>>, int> ends;   // (layer, point) -> made track ends there
        std::set<std::pair<int, std::pair<Coord, Coord>>> fixed;
        const auto key = [](int layer, Point p) { return std::make_pair(layer, std::make_pair(p.x, p.y)); };
        std::vector<std::size_t> mine;
        for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
            const core::Track& track = m_board.tracks[t];
            if (track.net != net) continue;
            if (m_madeTrack[t] && track.bow == 0) {   // an arc stays as it is, its ends too
                mine.push_back(t);
                ++ends[key(track.layer, track.a)];
                ++ends[key(track.layer, track.b)];
            } else {
                fixed.insert(key(track.layer, track.a));
                fixed.insert(key(track.layer, track.b));
            }
        }
        for (const core::Via& via : m_board.vias) {
            if (via.net != net) continue;
            for (int layer = 0; layer < m_layers; ++layer) fixed.insert(key(layer, via.position));
        }
        const auto atPad = [&](int layer, Point p) {
            for (const CopperItem& item : m_copper) {
                if (item.net == net && item.kind == CopperItem::Kind::Pad && item.onLayer(layer) &&
                    core::distance(Shape::circle(core::toVec(p), 0), item.shape) <= 1.0) {
                    return true;
                }
            }
            return false;
        };
        // A corner a run may pass through: two tracks of the run and nothing else.
        const auto through = [&](int layer, Point p) {
            const auto found = ends.find(key(layer, p));
            return found != ends.end() && found->second == 2 && !fixed.count(key(layer, p)) && !atPad(layer, p);
        };
        std::vector<char> used(m_board.tracks.size(), 0);
        std::vector<std::size_t> drop;
        std::vector<core::Track> laid;
        for (std::size_t start : mine) {
            if (used[start]) continue;
            const core::Track first = m_board.tracks[start];
            // Grow the run both ways from this track while the corners are plain.
            std::deque<Point> points{first.a, first.b};
            std::vector<std::size_t> run{start};
            used[start] = 1;
            for (int side = 0; side < 2; ++side) {
                while (true) {
                    const Point end = side == 0 ? points.back() : points.front();
                    if (!through(first.layer, end)) break;
                    std::size_t next = SIZE_MAX;
                    for (std::size_t t : mine) {
                        const core::Track& track = m_board.tracks[t];
                        if (!used[t] && track.layer == first.layer && track.width == first.width && (track.a == end || track.b == end)) {
                            next = t;
                            break;
                        }
                    }
                    if (next == SIZE_MAX) break;
                    used[next] = 1;
                    run.push_back(next);
                    const core::Track& track = m_board.tracks[next];
                    const Point other = track.a == end ? track.b : track.a;
                    if (side == 0) points.push_back(other);
                    else points.push_front(other);
                }
            }
            if (points.size() < 3) continue;
            std::vector<Point> path(points.begin(), points.end());
            // What else of the net touches the run between its ends - a track branching off the middle of a
            // piece, a via on it - stays where it is: the run is split there. A pad of the net under the
            // middle of the run leaves the run as it is.
            const auto onRun = [&](Point p, std::size_t k) {
                return core::pointSegmentDistance(core::toVec(p), core::toVec(path[k]), core::toVec(path[k + 1])) <= 1.0;
            };
            std::vector<Point> others;
            for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
                const core::Track& track = m_board.tracks[t];
                if (track.net != net || track.layer != first.layer || std::find(run.begin(), run.end(), t) != run.end()) continue;
                others.push_back(track.a);
                others.push_back(track.b);
            }
            for (const core::Via& via : m_board.vias) {
                if (via.net == net) others.push_back(via.position);
            }
            bool padUnder = false;
            for (const CopperItem& item : m_copper) {
                if (padUnder || item.net != net || item.kind != CopperItem::Kind::Pad || !item.onLayer(first.layer)) continue;
                const bool atEnd = core::distance(Shape::circle(core::toVec(path.front()), 0), item.shape) <= 1.0 ||
                                   core::distance(Shape::circle(core::toVec(path.back()), 0), item.shape) <= 1.0;
                if (atEnd) continue;
                for (std::size_t k = 0; k + 1 < path.size() && !padUnder; ++k) {
                    padUnder = core::distance(Shape::capsule(core::toVec(path[k]), core::toVec(path[k + 1]), 0), item.shape) <= 1.0;
                }
            }
            if (padUnder) continue;
            std::vector<char> anchor(path.size(), 0);
            anchor.front() = anchor.back() = 1;
            {
                std::vector<Point> split{path.front()};
                std::vector<char> fixedHere{1};
                for (std::size_t k = 0; k + 1 < path.size(); ++k) {
                    std::vector<Point> inside;
                    for (Point p : others) {
                        if (p != path[k] && p != path[k + 1] && onRun(p, k)) inside.push_back(p);
                    }
                    std::sort(inside.begin(), inside.end(), [&](Point u, Point v) {
                        return std::hypot(static_cast<double>(u.x - path[k].x), static_cast<double>(u.y - path[k].y)) <
                               std::hypot(static_cast<double>(v.x - path[k].x), static_cast<double>(v.y - path[k].y));
                    });
                    inside.erase(std::unique(inside.begin(), inside.end()), inside.end());
                    for (Point p : inside) {
                        split.push_back(p);
                        fixedHere.push_back(1);
                    }
                    split.push_back(path[k + 1]);
                    const bool touched = std::find(others.begin(), others.end(), path[k + 1]) != others.end();
                    fixedHere.push_back(k + 2 == path.size() || touched ? 1 : 0);
                }
                path = std::move(split);
                anchor = std::move(fixedHere);
            }
            // Greedy: from each corner, the farthest corner reachable straight or with one bend.
            std::vector<Point> better{path.front()};
            const auto octilinear = [](Point a, Point b) {
                const Coord dx = std::abs(b.x - a.x), dy = std::abs(b.y - a.y);
                return dx == 0 || dy == 0 || dx == dy;
            };
            const auto clear = [&](Point a, Point b) { return pieceClear(net, first.layer, core::toVec(a), core::toVec(b), first.width); };
            std::size_t i = 0;
            while (i + 1 < path.size()) {
                std::size_t reached = i + 1;
                std::vector<Point> via;   // the corner between, when the way has a bend
                std::size_t farthest = i + 1;
                while (farthest + 1 < path.size() && !anchor[farthest]) ++farthest;   // not past a point that stays
                for (std::size_t j = farthest; j > i + 1; --j) {
                    const Point a = path[i], b = path[j];
                    if (octilinear(a, b)) {
                        if (clear(a, b)) {
                            reached = j;
                            via.clear();
                            break;
                        }
                        continue;
                    }
                    const Coord dx = b.x - a.x, dy = b.y - a.y, slant = std::min(std::abs(dx), std::abs(dy));
                    const Point diagonal{dx < 0 ? -slant : slant, dy < 0 ? -slant : slant};
                    bool done = false;
                    for (const Point elbow : {Point{a.x + diagonal.x, a.y + diagonal.y}, Point{b.x - diagonal.x, b.y - diagonal.y}}) {
                        if (clear(a, elbow) && clear(elbow, b)) {
                            reached = j;
                            via = {elbow};
                            done = true;
                            break;
                        }
                    }
                    if (done) break;
                }
                better.insert(better.end(), via.begin(), via.end());
                better.push_back(path[reached]);
                i = reached;
            }
            // Fewer pieces in a straight line: drop corners that do not turn.
            std::vector<Point> corners{better.front()};
            for (std::size_t k = 1; k + 1 < better.size(); ++k) {
                const Point a = corners.back(), b = better[k], c = better[k + 1];
                const long double cross = static_cast<long double>(b.x - a.x) * (c.y - b.y) - static_cast<long double>(b.y - a.y) * (c.x - b.x);
                const long double dot = static_cast<long double>(b.x - a.x) * (c.x - b.x) + static_cast<long double>(b.y - a.y) * (c.y - b.y);
                if (cross == 0 && dot > 0) continue;
                if (b != a) corners.push_back(b);
            }
            corners.push_back(better.back());
            const auto length = [](const std::vector<Point>& points) {
                double sum = 0;
                for (std::size_t k = 1; k < points.size(); ++k) sum += std::hypot(static_cast<double>(points[k].x - points[k - 1].x), static_cast<double>(points[k].y - points[k - 1].y));
                return sum;
            };
            if (corners.size() >= path.size() && length(corners) >= length(path) - 1) continue;   // nothing gained
            drop.insert(drop.end(), run.begin(), run.end());
            for (std::size_t k = 1; k < corners.size(); ++k) {
                if (corners[k] == corners[k - 1]) continue;
                core::Track piece{net, first.layer, corners[k - 1], corners[k], first.width};
                piece.group = first.group;
                if (k == 1) piece.id = first.id;
                laid.push_back(piece);
            }
        }
        if (drop.empty()) return false;
        std::sort(drop.begin(), drop.end());
        for (std::size_t k = drop.size(); k-- > 0;) {
            m_board.tracks.erase(m_board.tracks.begin() + static_cast<std::ptrdiff_t>(drop[k]));
            m_madeTrack.erase(m_madeTrack.begin() + static_cast<std::ptrdiff_t>(drop[k]));
        }
        for (const core::Track& track : laid) {
            m_board.tracks.push_back(track);
            m_madeTrack.push_back(1);
        }
        return true;
    }

    void optimize(const std::vector<int>& nets, const std::map<int, std::string>& failed) {
        std::fill(m_history.begin(), m_history.end(), 0.0f);
        for (int pass = 0; pass < m_options.optimizePasses; ++pass) {
            bool improved = false;
            for (int net : nets) {
                if (failed.count(net)) {
                    continue;
                }
                std::vector<core::Track> tracks;
                std::vector<core::Via> vias;
                for (std::size_t t = 0; t < m_board.tracks.size(); ++t) {
                    if (m_madeTrack[t] && m_board.tracks[t].net == net) {
                        tracks.push_back(m_board.tracks[t]);
                    }
                }
                for (std::size_t v = 0; v < m_board.vias.size(); ++v) {
                    if (m_madeVia[v] && m_board.vias[v].net == net) {
                        vias.push_back(m_board.vias[v]);
                    }
                }
                if (tracks.empty() && vias.empty()) {
                    continue;
                }
                const double before = costOf(net);
                removeMade(net);
                std::string reason;
                // The slower search that finds the fewest turns: here a net is laid again only when it gets better.
                m_everyDirection = true;
                const bool routed = routeNet(net, false, reason);
                m_everyDirection = false;
                if (routed && costOf(net) < before - 0.05) {
                    improved = true;
                    continue;
                }
                removeMade(net);
                for (const core::Track& track : tracks) {
                    m_board.tracks.push_back(track);
                    m_madeTrack.push_back(1);
                }
                for (const core::Via& via : vias) {
                    m_board.vias.push_back(via);
                    m_madeVia.push_back(1);
                }
            }
            if (!improved) {
                break;
            }
        }
    }

    std::string widthText(int net) const {
        char buffer[32];
        std::snprintf(buffer, sizeof buffer, "%.3f mm", core::toMm(m_board.trackWidthOf(net)));
        return buffer;
    }

    // Half the perimeter of the box around the pads of each net with open connections.
    std::map<int, double> netSpans() const {
        std::map<int, double> spans;
        std::map<int, std::array<double, 4>> boxes;
        for (const core::Airwire& wire : core::findAirwires(m_board)) {
            auto [it, isNew] = boxes.try_emplace(wire.net, std::array<double, 4>{1e300, 1e300, -1e300, -1e300});
            for (Point p : {wire.from, wire.to}) {
                it->second[0] = std::min(it->second[0], static_cast<double>(p.x));
                it->second[1] = std::min(it->second[1], static_cast<double>(p.y));
                it->second[2] = std::max(it->second[2], static_cast<double>(p.x));
                it->second[3] = std::max(it->second[3], static_cast<double>(p.y));
            }
        }
        for (const auto& [net, box] : boxes) {
            spans[net] = (box[2] - box[0]) + (box[3] - box[1]);
        }
        return spans;
    }

    Board& m_board;
    Options m_options;
    Coord m_grid = 0;
    Coord m_originX = 0, m_originY = 0;
    int m_width = 0, m_height = 0, m_layers = 0, m_cells = 0;

    std::vector<char> m_madeTrack;  // parallel to board.tracks: 1 = added by this run
    std::vector<char> m_madeVia;    // parallel to board.vias
    std::vector<std::uint8_t> m_inside;
    std::vector<std::uint8_t> m_track;  // per layer and cell: may a track centre be here
    std::vector<std::uint8_t> m_via;    // per cell: may a via centre be here
    std::vector<std::uint8_t> m_viaOn;  // the same per layer and cell, for blind and buried vias (only with m_spans)
    std::vector<std::pair<int, int>> m_spans;   // the blind and buried vias of the rules, first and last layer
    static constexpr std::int8_t kByVia = -2;   // direction of a state reached through a via
    std::vector<CopperItem> m_copper;   // the copper of the board when the current net started
    std::vector<std::size_t> m_zoneItems;   // the pieces of poured copper among m_copper
    std::optional<std::set<int>> m_heldNets;   // nets whose vias slideVias() leaves: pairs, length groups, pours
    std::vector<Vec2> m_copperLow, m_copperHigh;  // the boxes around those pieces
    // Those pieces by the square of the board they reach into (with the largest clearance around them).
    static constexpr double kBin = 2'000'000;  // 2 mm
    std::vector<std::vector<int>> m_bins;
    std::vector<std::vector<int>> m_zoneBins;   // the same for the pieces of poured copper
    int m_binsAcross = 0, m_binsDown = 0;
    std::size_t m_binned = 0;  // how many pieces were sorted; not all of m_copper when it has changed since
    static int binOf(double at, core::Coord origin, int count) {
        return std::clamp(static_cast<int>(std::floor((at - static_cast<double>(origin)) / kBin)), 0, count - 1);
    }
    std::vector<Shape> m_holes;         // holes without copper; they do not change while routing
    std::vector<Attach> m_attach;
    int m_budget = 0;                // how many more times a net may be taken out
    bool m_boundDetours = false;     // a free search gives up past a detour (search)
    // The part of the grid a net is routed in, in cells (inclusive). Outside it every cell is blocked, so
    // filling the grids and searching cost only what the net needs. The whole board when x1 < 0.
    int m_winX0 = 0, m_winY0 = 0, m_winX1 = -1, m_winY1 = -1;
    bool windowed() const { return m_winX1 >= 0; }
    bool m_windowFailed = false;     // the last routeNetIn failed in its window
    std::vector<core::LayerUse> m_layerUse;  // per layer: what the rules say it is for
    std::vector<float> m_layerCost;  // per layer: how much dearer a track is there for the current net
    std::vector<int> m_reserve;      // per node: the net whose pad's way out this is (reserveWaysOut), 0 none, -1 two
    int m_net = 0;                   // the net being routed
    float m_softPenalty = kSoftPenalty;  // what a step over another net's copper costs (negotiate raises it)
    std::vector<std::uint8_t> m_pour;                 // per node: another net's pour covers this cell (empty when none does in part)
    std::vector<std::vector<int>> m_zoneCells;        // the cells each pour with an outline of its own covers
    mutable std::map<std::pair<int, int>, core::Coord> m_widthOn;  // by net and layer
    mutable std::map<std::array<int, 3>, core::Coord> m_pairGap;  // the clearance of two nets on a layer, with rules between pairs of nets
    std::vector<core::Coord> m_areaWidths;                          // the track widths areas ask for (findAreaCells)
    std::vector<std::pair<core::Coord, core::Coord>> m_areaVias;    // and their vias: diameter, drill
    std::vector<std::uint8_t> m_widthClass, m_viaClass;             // which of them a cell has
    const std::uint8_t* m_only = nullptr;                           // marks go only to cells of this class
    std::uint8_t m_onlyClass = 0;
    bool m_areaClearances = false;                                  // an area has a clearance of its own
    const CellBox* m_onlyBox = nullptr;                             // where the cells of that class are
    std::vector<CellBox> m_widthBoxes, m_viaBoxes;                  // by layer and class; by class
    mutable std::vector<core::Coord> m_netClearance;  // of every net, by its class; the rules do not change while routing
    std::vector<std::map<double, std::vector<int>>> m_padCells;  // for each pad and reach, the cells it blocks
    struct KeyHash {
        std::size_t operator()(const std::array<double, 6>& key) const noexcept {
            std::size_t h = 1469598103934665603ull;
            for (double v : key) { h ^= std::hash<double>{}(v); h *= 1099511628211ull; }
            return h;
        }
    };
    std::unordered_map<std::array<double, 6>, std::vector<int>, KeyHash> m_laidCells;   // markLaid: cells of a capsule and a reach
    struct BaseGrids {
        std::vector<std::uint8_t> track, via, viaOn;
    };
    std::map<std::vector<double>, BaseGrids> m_baseGrids;  // by half track on each layer and half via
    std::vector<std::uint8_t> m_zoneWhole;            // the pour covers the whole board
    std::set<int> m_zoneNets;        // nets with poured copper
    std::vector<float> m_history;    // per node: extra cost of cells nets have fought over

    // By state: a node, or a node and the direction it was reached in (search).
    // What a search keeps of each node and of each direction a node is reached in, together: a search goes through memory
    // all over, and what it needs of one place it then finds in one place. Made new when the stamp is of another search.
    struct SearchState {
        std::uint32_t stamp = 0;
        float cost = 0;
        int parent = -1;
        std::int8_t direction = -1;
    };
    struct SearchNode {
        std::uint32_t stamp = 0;
        float cheapest = 0;       // the cheapest way to it so far, in whatever direction
        float targetCost = -1;    // cost of ending here, -1 = not a target
        float left = -1;          // what is left from here, as far as can be told (search), -1 = not asked yet
        bool finished = false;
    };
    std::vector<SearchState> m_states;
    std::vector<SearchNode> m_nodes;
    static constexpr std::size_t kMostTurnNodes = 12'000'000;   // about 1.9 GB with a state for each direction
    std::uint32_t m_generation = 0;
    bool m_everyDirection = false;        // this search keeps a cell once for each direction (Options::directions)
};

}  // namespace

int straighten(Board& board, const std::vector<std::size_t>& tracks, int* viasMoved) {
    if (viasMoved) *viasMoved = 0;
    Router router(board, Options{}, true);
    return router.straightenTracks(tracks, viasMoved);
}

namespace {

// Tracks that end on nothing are taken away again: they led to a piece of a pour which is not there any more, because
// it touched nothing else, or belong to a net that did not get all of its connections. So are vias only a pour is at,
// whose track was taken out. Only what this run laid; `before` and `viasBefore` are the tracks and vias there were.
bool removeLooseEndsOnce(Board& board, const std::vector<core::Track>& before, const std::vector<core::Via>& viasBefore) {
    const auto same = [](const core::Track& a, const core::Track& b) {
        return a.net == b.net && a.layer == b.layer && a.width == b.width && ((a.a == b.a && a.b == b.b) || (a.a == b.b && a.b == b.a));
    };
    bool any = false;
    for (int round = 0; round < 50; ++round) {
        const std::vector<core::CopperItem> items = core::collectCopper(board);
        std::vector<std::size_t> loose;
        for (std::size_t t = 0; t < board.tracks.size(); ++t) {
            const core::Track& track = board.tracks[t];
            if (track.locked) continue;
            if (std::any_of(before.begin(), before.end(), [&](const core::Track& old) { return same(old, track); })) continue;
            const auto held = [&](Point end) {
                const Shape tip = Shape::circle(core::toVec(end), 0);
                return std::any_of(items.begin(), items.end(), [&](const core::CopperItem& item) {
                    return item.net == track.net && item.onLayer(track.layer) && !(item.kind == core::CopperItem::Kind::Track && item.index == static_cast<int>(t)) &&
                           core::distance(tip, item.shape) <= 1000.0;
                });
            };
            if (!held(track.a) || !held(track.b)) loose.push_back(t);
        }
        std::vector<std::size_t> alone;
        for (std::size_t v = 0; v < board.vias.size(); ++v) {
            const core::Via& via = board.vias[v];
            if (via.locked || std::any_of(viasBefore.begin(), viasBefore.end(), [&](const core::Via& old) { return old.net == via.net && old.position == via.position; })) continue;
            const Shape tip = Shape::circle(core::toVec(via.position), static_cast<double>(via.diameter) / 2);
            std::set<int> layers;   // on which it joins copper
            bool needed = false;
            for (const core::CopperItem& item : items) {
                if (item.net != via.net || (item.kind == core::CopperItem::Kind::Via && item.index == static_cast<int>(v)) || core::distance(tip, item.shape) > 0) continue;
                needed = needed || item.layer < 0;
                layers.insert(item.layer);
            }
            if (!needed && layers.size() < 2) alone.push_back(v);
        }
        // A track with a free end may still join others along its length: what is needed stays.
        const std::size_t open = core::findAirwires(board).size();
        const auto without = [&](const std::vector<std::size_t>& tracks, const std::vector<std::size_t>& vias) {
            Board tried = board;
            for (auto t = tracks.rbegin(); t != tracks.rend(); ++t) tried.tracks.erase(tried.tracks.begin() + static_cast<std::ptrdiff_t>(*t));
            for (auto v = vias.rbegin(); v != vias.rend(); ++v) tried.vias.erase(tried.vias.begin() + static_cast<std::ptrdiff_t>(*v));
            if (core::findAirwires(tried).size() > open) return false;
            board.tracks = std::move(tried.tracks);
            board.vias = std::move(tried.vias);
            return true;
        };
        if (loose.empty() && alone.empty()) break;
        bool taken = without(loose, alone);
        if (!taken) {
            for (auto t = loose.rbegin(); t != loose.rend(); ++t) taken = without({*t}, {}) || taken;
            for (auto v = alone.rbegin(); v != alone.rend(); ++v) taken = without({}, {*v}) || taken;
        }
        // One that others join along its length ends where the last of them does.
        for (std::size_t t = 0; !taken && t < loose.size(); ++t) {
            const core::Track track = board.tracks[loose[t]];
            if (track.bow != 0) continue;
            const Vec2 a = core::toVec(track.a), b = core::toVec(track.b);
            const double dx = b.x - a.x, dy = b.y - a.y, all = dx * dx + dy * dy;
            double first = 1, last = 0;
            const auto reaches = [&](Vec2 p) {
                const double at = all > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / all, 0.0, 1.0) : 0.0;
                first = std::min(first, at), last = std::max(last, at);
            };
            const Shape along = Shape::capsule(a, b, 0);
            for (const core::CopperItem& item : items) {
                if (item.net != track.net || !item.onLayer(track.layer) || (item.kind == core::CopperItem::Kind::Track && item.index == static_cast<int>(loose[t]))) continue;
                if (core::distance(along, item.shape) > 1000.0) continue;
                if (item.kind == core::CopperItem::Kind::Track) {
                    const core::Track& other = board.tracks[static_cast<std::size_t>(item.index)];
                    for (Point end : {other.a, other.b}) if (core::distance(along, Shape::circle(core::toVec(end), 0)) <= 1000.0) reaches(core::toVec(end));
                } else if (item.kind == core::CopperItem::Kind::Via) {
                    reaches(core::toVec(board.vias[static_cast<std::size_t>(item.index)].position));
                } else {
                    for (int i = 0; i <= 64; ++i) {   // as far as the pad or the pour goes
                        const Vec2 p{a.x + dx * i / 64, a.y + dy * i / 64};
                        if (core::distance(Shape::circle(p, 0), item.shape) <= 1000.0) reaches(p);
                    }
                }
            }
            if (first >= last || (first <= 0 && last >= 1)) continue;
            const auto pointAt = [&](double at) { return Point{track.a.x + static_cast<Coord>(std::llround(dx * at)), track.a.y + static_cast<Coord>(std::llround(dy * at))}; };
            Board tried = board;
            core::Track& shorter = tried.tracks[loose[t]];
            if (first > 0) shorter.a = pointAt(first);
            if (last < 1) shorter.b = pointAt(last);
            if (core::findAirwires(tried).size() > open) continue;
            board.tracks[loose[t]] = shorter;
            taken = true;
        }
        if (!taken) break;
        any = true;
    }
    if (any && !board.zones.empty()) core::fillZones(board);
    return any;
}

void removeLooseEnds(Board& board, const std::vector<core::Track>& before, const std::vector<core::Via>& viasBefore) {
    // Copper poured anew where a loose piece was may leave another one that ended on it.
    for (int pass = 0; pass < 4 && removeLooseEndsOnce(board, before, viasBefore) && !board.zones.empty(); ++pass) {}
}

}  // namespace

Result autoroute(Board& board, const Options& options) {
    const std::vector<core::Track> tracksBefore = board.tracks;
    const std::vector<core::Via> viasBefore = board.vias;
    int pairs = 0;
    std::vector<std::string> notes;
    // Ball grids first: their inner balls reach the other layers through vias of their own.
    int fanoutVias = 0;
    std::vector<std::string> fanoutNotes;
    std::vector<std::pair<std::string, FanoutResult>> fanouts;
    if (options.fanout && options.nets.empty()) {
        for (int f = 0; f < static_cast<int>(board.footprints.size()); ++f) {
            if (!isBallGrid(board, f)) continue;
            const FanoutResult done = fanoutForRouting(board, f);
            fanoutVias += done.vias;
            std::string note = board.footprints[static_cast<std::size_t>(f)].reference + ": " + std::to_string(done.vias) + " vias";
            for (const std::string& line : done.notes) note += "; " + line;
            fanoutNotes.push_back(note);
            fanouts.emplace_back(board.footprints[static_cast<std::size_t>(f)].reference, done);
        }
    }
    if (options.pairs) {
        const auto wanted = [&](int net) { return options.nets.empty() || std::find(options.nets.begin(), options.nets.end(), net) != options.nets.end(); };
        std::set<int> open;
        for (const core::Airwire& wire : core::findAirwires(board)) open.insert(wire.net);
        for (const core::DiffPair& pair : core::findDiffPairs(board)) {
            if (!wanted(pair.positive) || !wanted(pair.negative) || !open.count(pair.positive) || !open.count(pair.negative)) continue;
            // Only a pair with nothing laid yet: what is there was laid on purpose.
            if (std::any_of(board.tracks.begin(), board.tracks.end(), [&](const core::Track& t) { return t.net == pair.positive || t.net == pair.negative; })) continue;
            const PairRouteResult done = routeDiffPair(board, pair);
            if (done.done) {
                ++pairs;
            } else {
                notes.push_back(pair.name + ": " + done.reason);
            }
        }
    }
    Router router(board, options);
    Result result = router.run();
    std::pair<std::vector<char>, std::vector<char>> made = router.made();
    // What found no way is looked for once more on a finer grid: between tracks laid as close as the rules allow, a
    // track fits that the cells of the first grid miss.
    double wide = 0, high = 0;
    if (board.outline.size() >= 3) {
        const auto [x0, x1] = std::minmax_element(board.outline.begin(), board.outline.end(), [](Point a, Point b) { return a.x < b.x; });
        const auto [y0, y1] = std::minmax_element(board.outline.begin(), board.outline.end(), [](Point a, Point b) { return a.y < b.y; });
        wide = static_cast<double>(x1->x - x0->x), high = static_cast<double>(y1->y - y0->y);
    }
    for (Coord grid = options.grid / 2; options.refine && wide > 0 && !result.stopped && result.failed > 0 && grid >= core::fromMm(0.02); grid /= 2) {
        const double cells = wide / static_cast<double>(grid) * high / static_cast<double>(grid) * board.copperLayers;
        if (cells > 30e6) break;
        Options finer = options;
        finer.grid = grid;
        finer.pairs = finer.fanout = false;
        finer.nets.clear();
        for (const NetResult& net : result.nets) {
            if (!net.routed) finer.nets.push_back(net.net);
        }
        if (finer.nets.size() > 25) break;   // the board is too full, not the grid too coarse
        const Board earlier = board;
        const std::size_t openEarlier = core::findAirwires(board).size();
        // What the first run laid may be taken out here too; what was there before it stays.
        Router again(board, finer);
        again.setMade(made);
        const Result more = again.run(true);
        result.ripups += more.ripups;
        result.seconds += more.seconds;
        result.stopped = more.stopped;
        if (core::findAirwires(board).size() >= openEarlier) {
            board = earlier;
            continue;
        }
        made = again.made();
        // Told anew for every net: others were taken out and laid again as well.
        std::set<int> open;
        for (const core::Airwire& wire : core::findAirwires(board)) open.insert(wire.net);
        for (NetResult& net : result.nets) {
            const auto found = std::find_if(more.nets.begin(), more.nets.end(), [&](const NetResult& other) { return other.net == net.net; });
            net.routed = !open.count(net.net);
            net.lengthMm = 0;
            net.vias = 0;
            for (std::size_t t = 0; t < board.tracks.size(); ++t) {
                if (made.first[t] && board.tracks[t].net == net.net) net.lengthMm += std::hypot(static_cast<double>(board.tracks[t].b.x - board.tracks[t].a.x), static_cast<double>(board.tracks[t].b.y - board.tracks[t].a.y)) / 1e6;
            }
            for (std::size_t v = 0; v < board.vias.size(); ++v) net.vias += made.second[v] && board.vias[v].net == net.net;
            if (net.routed) {
                net.reason.clear();
                net.walledIn = false;
            } else if (!net.walledIn) {   // what the parts wall in stays so on a finer grid
                net.reason = found != more.nets.end() ? found->reason : "no free path was found";
            }
        }
        result.routed = static_cast<int>(std::count_if(result.nets.begin(), result.nets.end(), [](const NetResult& net) { return net.routed; }));
        result.failed = static_cast<int>(result.nets.size()) - result.routed;
    }
    removeLooseEnds(board, tracksBefore, viasBefore);
    result.pairs = pairs;
    result.pairNotes = notes;
    result.fanoutVias = fanoutVias;
    result.fanoutNotes = fanoutNotes;
    result.fanouts = fanouts;
    return result;
}

}  // namespace ctrleda::route
