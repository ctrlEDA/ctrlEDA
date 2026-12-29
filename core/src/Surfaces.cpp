#include "ctrleda/core/Surfaces.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <unordered_map>

namespace ctrleda::core {
namespace {

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, double f) { return {a.x * f, a.y * f, a.z * f}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 unit(Vec3 a) {
    const double l = length(a);
    return l > 0 ? a * (1 / l) : Vec3{0, 0, 1};
}
Vec3 across(Vec3 axis) { return unit(cross(axis, std::abs(axis.x) < 0.6 ? Vec3{1, 0, 0} : Vec3{0, 1, 0})); }

constexpr double kPi = 3.14159265358979323846;
constexpr double kMostTurn = 0.55;      // radians between neighbouring strips of a round surface, at most
constexpr double kFineTurn = 0.32;     // the same for one that does not go all the way round
constexpr double kChordError = 0.01;    // mm a straight edge may leave the round surface it bounds

// The circle through three points of a plane.
bool circleThrough(double ax, double ay, double bx, double by, double cx, double cy, double& x, double& y, double& r) {
    const double d = 2 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    const double size = std::max({std::hypot(ax - bx, ay - by), std::hypot(bx - cx, by - cy), 1e-12});
    if (std::abs(d) < 1e-6 * size * size) return false;
    const double a = ax * ax + ay * ay, b = bx * bx + by * by, c = cx * cx + cy * cy;
    x = (a * (by - cy) + b * (cy - ay) + c * (ay - by)) / d;
    y = (a * (cx - bx) + b * (ax - cx) + c * (bx - ax)) / d;
    r = std::hypot(ax - x, ay - y);
    return true;
}

class Finder {
public:
    explicit Finder(const Mesh3& mesh) { weld(mesh); }

    SolidModel run() {
        orient();
        join();
        roundSurfaces();
        tidy();
        flatSurfaces();
        demote();
        SolidModel model = assemble();
        // A face whose bound runs over itself is none (folds of next to no width in the triangles do that), nor is a round
        // one that does not meet the faces beside it: those fall back to flat ones, and at last to their triangles.
        bool flat = false;
        for (int round = 0; round < 7 && !m_wrong.empty(); ++round) {
            std::vector<int> wrong = std::move(m_wrong);
            m_wrong.clear();
            std::sort(wrong.begin(), wrong.end());
            wrong.erase(std::unique(wrong.begin(), wrong.end()), wrong.end());
            m_foldsApart = true;
            for (int p : wrong) {
                if (round < 4 && m_surfaces[static_cast<std::size_t>(p)].kind != Surface3::Kind::Plane && cutPinches(p)) continue;
                std::vector<int> members;
                for (std::size_t t = 0; t < m_triangles.size(); ++t) if (m_triangles[t].patch == p) members.push_back(static_cast<int>(t));
                for (int t : members) tri(t).patch = -1;
                if (flat) for (int t : members) keep(planeOf(t), true, {t});
            }
            flatSurfaces();
            flat = flat || round >= 4;
            model = assemble();
        }
        return model;
    }

private:
    struct Triangle {
        std::array<int, 3> v;
        Vec3 normal;
        double height = 0;            // the shortest: a sliver has no direction of its own
        std::uint32_t colour = 0;
        std::array<int, 3> beside{-1, -1, -1};   // half-edge (triangle * 3 + k) on the other side of the edge v[k] -> v[k + 1]
        int patch = -1;
    };
    struct Curve {
        bool round = false;
        Vec3 centre, axis;
        double radius = 0;
        bool same(const Curve& other, double eps) const {
            return round == other.round && (!round || (std::abs(radius - other.radius) < 4 * eps && length(centre - other.centre) < 4 * eps && std::abs(dot(axis, other.axis)) > 0.9999));
        }
    };

    std::vector<Vec3> m_points;
    std::vector<Triangle> m_triangles;
    std::vector<Surface3> m_surfaces;     // of each patch
    std::vector<char> m_outward;
    std::vector<std::vector<int>> m_members;
    double m_eps = 1e-4;

    int startOf(int half) const { return m_triangles[static_cast<std::size_t>(half / 3)].v[static_cast<std::size_t>(half % 3)]; }
    int endOf(int half) const { return m_triangles[static_cast<std::size_t>(half / 3)].v[static_cast<std::size_t>((half % 3 + 1) % 3)]; }
    Vec3 at(int point) const { return m_points[static_cast<std::size_t>(point)]; }
    Triangle& tri(int t) { return m_triangles[static_cast<std::size_t>(t)]; }
    const Triangle& tri(int t) const { return m_triangles[static_cast<std::size_t>(t)]; }
    int besideHalf(int half) const { return tri(half / 3).beside[static_cast<std::size_t>(half % 3)]; }
    bool sliver(const Triangle& t) const { return t.height < 4 * m_eps; }

    // One point for corners in one place; triangles that are none are left out.
    void weld(const Mesh3& mesh) {
        double span = 0;
        for (int k = 0; k < 3; ++k) span = std::max(span, static_cast<double>(mesh.max[k] - mesh.min[k]));
        // A library keeps corners in steps of 1/65535 of the size of the model; fresh from a STEP file they are as good as
        // a float is.
        bool stepped = span > 0;
        for (std::size_t i = 0; i < mesh.vertices.size() && stepped; i += 1 + mesh.vertices.size() / 3000) {
            const double low = mesh.min[i % 3], size = static_cast<double>(mesh.max[i % 3]) - low, at = (mesh.vertices[i] - low) / std::max(size, 1e-9) * 65535;
            stepped = size < 1e-6 || std::abs(at - std::round(at)) * size / 65535 < 1e-5 + 1e-6 * span;
        }
        m_eps = 1e-5 + 1e-6 * span + (stepped ? span / 65535 : 0);
        const double cell = std::max(2e-5, span * 1e-6);
        std::unordered_map<std::uint64_t, std::vector<int>> cells;
        const auto key = [](long long x, long long y, long long z) {
            return static_cast<std::uint64_t>(x) * 73856093u ^ static_cast<std::uint64_t>(y) * 19349663u ^ static_cast<std::uint64_t>(z) * 83492791u;
        };
        const auto pointAt = [&](Vec3 p) {
            const long long x = std::llround(p.x / cell), y = std::llround(p.y / cell), z = std::llround(p.z / cell);
            for (long long dx = -1; dx <= 1; ++dx) for (long long dy = -1; dy <= 1; ++dy) for (long long dz = -1; dz <= 1; ++dz) {
                const auto found = cells.find(key(x + dx, y + dy, z + dz));
                if (found == cells.end()) continue;
                for (int known : found->second) if (length(at(known) - p) < cell) return known;
            }
            m_points.push_back(p);
            cells[key(x, y, z)].push_back(static_cast<int>(m_points.size()) - 1);
            return static_cast<int>(m_points.size()) - 1;
        };
        for (std::size_t t = 0; t < mesh.triangles(); ++t) {
            Triangle made;
            for (std::size_t k = 0; k < 3; ++k) {
                const float* v = &mesh.vertices[t * 9 + k * 3];
                made.v[k] = pointAt({v[0], v[1], v[2]});
            }
            if (made.v[0] == made.v[1] || made.v[1] == made.v[2] || made.v[2] == made.v[0]) continue;
            const Vec3 a = at(made.v[0]), b = at(made.v[1]), c = at(made.v[2]), n = cross(b - a, c - a);
            const double longest = std::max({length(b - a), length(c - b), length(a - c)});
            made.height = length(n) / longest;
            made.normal = unit(n);
            made.colour = t < mesh.colours.size() ? mesh.colours[t] : 0x9aa3ad;
            m_triangles.push_back(made);
        }
    }

    // Turns the triangles of each body the same way round, outside out: the kernel gives the triangles of a face as the
    // surface under it runs, and libraries keep them so.
    void orient() {
        std::unordered_map<std::uint64_t, std::array<int, 3>> edges;   // how many triangles, and the first two half-edges
        edges.reserve(m_triangles.size() * 2);
        const auto keyOf = [&](int h) {
            const std::uint64_t a = static_cast<std::uint64_t>(startOf(h)), b = static_cast<std::uint64_t>(endOf(h));
            return (std::min(a, b) << 32) | std::max(a, b);
        };
        for (int h = 0; h < static_cast<int>(m_triangles.size()) * 3; ++h) {
            auto& entry = edges[keyOf(h)];
            if (entry[0] < 2) entry[static_cast<std::size_t>(entry[0] + 1)] = h;
            ++entry[0];
        }
        std::vector<std::array<int, 3>> next(m_triangles.size(), {-1, -1, -1});
        for (const auto& [key, entry] : edges) {
            if (entry[0] != 2) continue;
            next[static_cast<std::size_t>(entry[1] / 3)][static_cast<std::size_t>(entry[1] % 3)] = entry[2];
            next[static_cast<std::size_t>(entry[2] / 3)][static_cast<std::size_t>(entry[2] % 3)] = entry[1];
        }
        std::vector<int> turned(m_triangles.size(), -1);
        struct Part {
            std::vector<int> triangles;
            double room = 0;
            Vec3 low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
        };
        std::vector<Part> inside;    // those that ran the same way round all over, but inside out
        std::vector<Part> others;
        double all = 0;
        for (int first = 0; first < static_cast<int>(m_triangles.size()); ++first) {
            if (turned[static_cast<std::size_t>(first)] >= 0) continue;
            std::vector<int> body{first};
            turned[static_cast<std::size_t>(first)] = 0;
            double room = 0;
            const Vec3 middle = at(tri(first).v[0]);
            for (std::size_t i = 0; i < body.size(); ++i) {
                const int t = body[i], way = turned[static_cast<std::size_t>(t)];
                const Triangle& here = tri(t);
                room += (way ? -1 : 1) * dot(at(here.v[0]) - middle, cross(at(here.v[1]) - middle, at(here.v[2]) - middle));
                for (int k = 0; k < 3; ++k) {
                    const int g = next[static_cast<std::size_t>(t)][static_cast<std::size_t>(k)];
                    if (g < 0 || turned[static_cast<std::size_t>(g / 3)] >= 0) continue;
                    const bool against = startOf(t * 3 + k) == endOf(g);
                    turned[static_cast<std::size_t>(g / 3)] = against ? way : 1 - way;
                    body.push_back(g / 3);
                }
            }
            all += room;
            Part part{std::move(body), room, {1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
            bool asGiven = true;
            for (int t : part.triangles) {
                asGiven = asGiven && turned[static_cast<std::size_t>(t)] == 0;
                for (int v : tri(t).v) {
                    const Vec3 p = at(v);
                    part.low = {std::min(part.low.x, p.x), std::min(part.low.y, p.y), std::min(part.low.z, p.z)};
                    part.high = {std::max(part.high.x, p.x), std::max(part.high.y, p.y), std::max(part.high.z, p.z)};
                }
            }
            if (room < 0 && asGiven) inside.push_back(std::move(part));
            else {
                if (room < 0) for (int t : part.triangles) turned[static_cast<std::size_t>(t)] ^= 1;
                others.push_back(std::move(part));
            }
        }
        // Inside out within another body they are the walls of a hollow in it; else, or when the whole model is, turned too.
        for (const Part& part : inside) {
            const bool hollow = all > 0 && std::any_of(others.begin(), others.end(), [&](const Part& o) {
                return std::abs(o.room) > -part.room && o.low.x <= part.low.x && o.low.y <= part.low.y && o.low.z <= part.low.z && o.high.x >= part.high.x && o.high.y >= part.high.y && o.high.z >= part.high.z;
            });
            if (!hollow) for (int t : part.triangles) turned[static_cast<std::size_t>(t)] ^= 1;
        }
        for (std::size_t t = 0; t < m_triangles.size(); ++t) {
            if (!turned[t]) continue;
            std::swap(m_triangles[t].v[1], m_triangles[t].v[2]);
            m_triangles[t].normal = m_triangles[t].normal * -1;
        }
    }

    // Which triangles share an edge. Where several bodies touch in one edge, each triangle belongs to the one that is
    // first met turning into the body.
    void join() {
        std::unordered_map<std::uint64_t, std::vector<int>> edges;
        edges.reserve(m_triangles.size() * 2);
        for (int h = 0; h < static_cast<int>(m_triangles.size()) * 3; ++h) {
            const std::uint64_t a = static_cast<std::uint64_t>(startOf(h)), b = static_cast<std::uint64_t>(endOf(h));
            edges[(std::min(a, b) << 32) | std::max(a, b)].push_back(h);
        }
        const auto pair = [&](int g, int h) {
            tri(g / 3).beside[static_cast<std::size_t>(g % 3)] = h;
            tri(h / 3).beside[static_cast<std::size_t>(h % 3)] = g;
        };
        for (const auto& [key, halves] : edges) {
            if (halves.size() == 2) {
                if (startOf(halves[0]) == endOf(halves[1])) pair(halves[0], halves[1]);
                continue;
            }
            if (halves.size() < 2 || halves.size() % 2 != 0) continue;
            const int first = startOf(halves[0]);
            const Vec3 line = unit(at(endOf(halves[0])) - at(first)), x = across(line), y = cross(line, x);
            std::vector<std::pair<double, int>> forward, backward;
            for (int h : halves) {
                const Vec3 out = at(tri(h / 3).v[static_cast<std::size_t>((h % 3 + 2) % 3)]) - at(first);
                (startOf(h) == first ? forward : backward).push_back({std::atan2(dot(out, y), dot(out, x)), h});
            }
            if (forward.size() != backward.size()) continue;
            std::set<int> taken;
            for (const auto& [angle, h] : forward) {
                // Seen along the edge the body lies clockwise of a triangle that runs along it.
                double least = 1e9;
                int best = -1;
                for (const auto& [other, g] : backward) {
                    double turn = angle - other;
                    while (turn <= 1e-9) turn += 2 * kPi;
                    if (turn < least && !taken.count(g)) least = turn, best = g;
                }
                if (best >= 0) taken.insert(best), pair(h, best);
            }
        }
    }

    // ---- round surfaces ------------------------------------------------------

    // Whether a triangle lies on a surface: its corners on it, and it faces as the surface does.
    bool on(const Triangle& t, const Surface3& s, bool outward, double slack) const {
        for (int p : t.v) if (std::abs(s.distance(at(p))) > slack) return false;
        if (s.kind != Surface3::Kind::Plane) {
            // Not a flat cut off a round body, whose corners are on it as well.
            const std::array<Vec3, 3> ways{s.normal(at(t.v[0])), s.normal(at(t.v[1])), s.normal(at(t.v[2]))};
            for (std::size_t k = 0; k < 3; ++k) if (dot(ways[k], ways[(k + 1) % 3]) < std::cos(kMostTurn * 1.1)) return false;
        }
        if (sliver(t) && !(m_foldsApart && s.kind == Surface3::Kind::Plane)) return true;
        const Vec3 middle = (at(t.v[0]) + at(t.v[1]) + at(t.v[2])) * (1.0 / 3);
        return dot(t.normal, s.normal(middle)) * (outward ? 1 : -1) > (s.kind == Surface3::Kind::Plane ? 0.98 : 0.93);
    }

    // All triangles of one colour joined to `seeds` that lie on the surface; with `others` also those another round
    // surface has already: where two run into each other smoothly, the first to come takes what is on both.
    std::vector<int> grow(const std::vector<int>& seeds, const Surface3& s, bool outward, double slack, bool others = false) {
        std::vector<int> found;
        ++m_round;
        m_seen.resize(m_triangles.size(), 0);
        const std::uint32_t colour = tri(seeds.front()).colour;
        for (int t : seeds) {
            if (m_seen[static_cast<std::size_t>(t)] == m_round || !on(tri(t), s, outward, slack)) continue;
            m_seen[static_cast<std::size_t>(t)] = m_round;
            found.push_back(t);
        }
        for (std::size_t i = 0; i < found.size(); ++i) {
            for (int h : tri(found[i]).beside) {
                if (h < 0) continue;
                const int t = h / 3;
                if (m_seen[static_cast<std::size_t>(t)] == m_round || (tri(t).patch >= 0 && !others) || tri(t).colour != colour || !on(tri(t), s, outward, slack)) continue;
                m_seen[static_cast<std::size_t>(t)] = m_round;
                found.push_back(t);
            }
        }
        return found;
    }
    std::vector<int> m_seen;
    int m_round = 0;

    std::vector<int> cornersOf(const std::vector<int>& triangles) const {
        std::vector<int> corners;
        for (int t : triangles) for (int p : tri(t).v) corners.push_back(p);
        std::sort(corners.begin(), corners.end());
        corners.erase(std::unique(corners.begin(), corners.end()), corners.end());
        return corners;
    }

    // Brings a surface as near to its corners as it gets: least squares over what it is made of. A torus and a sphere
    // keep their axis.
    void refine(Surface3& s, const std::vector<int>& corners) const {
        using Kind = Surface3::Kind;
        const bool turns = s.kind == Kind::Cylinder || s.kind == Kind::Cone || m_axisTurns;
        const Vec3 x = across(s.axis), y = cross(s.axis, x);
        const auto changed = [&](const std::array<double, 7>& by) {
            Surface3 made = s;
            made.origin = s.origin + x * by[0] + y * by[1] + s.axis * by[2];
            if (turns) made.axis = unit(s.axis + x * by[3] + y * by[4]);
            made.radius += by[5];
            made.second += by[6];
            return made;
        };
        std::vector<int> free{0, 1};
        if (s.kind != Kind::Cylinder) free.push_back(2);
        if (turns) free.insert(free.end(), {3, 4});
        if (s.kind != Kind::Cone) free.push_back(5);
        if (s.kind == Kind::Torus || s.kind == Kind::Cone) free.push_back(6);
        const std::size_t n = free.size(), stride = std::max<std::size_t>(1, corners.size() / 400);
        const double step = 1e-5;
        for (int round = 0; round < 6; ++round) {
            std::array<std::array<double, 8>, 7> m{};
            double before = 0;
            std::array<Surface3, 7> moved;
            for (std::size_t i = 0; i < n; ++i) {
                std::array<double, 7> by{};
                by[static_cast<std::size_t>(free[i])] = step;
                moved[i] = changed(by);
            }
            for (std::size_t c = 0; c < corners.size(); c += stride) {
                const Vec3 p = at(corners[c]);
                const double d = s.distance(p);
                before += d * d;
                std::array<double, 7> slope{};
                for (std::size_t i = 0; i < n; ++i) slope[i] = (moved[i].distance(p) - d) / step;
                for (std::size_t i = 0; i < n; ++i) {
                    for (std::size_t k = 0; k < n; ++k) m[i][k] += slope[i] * slope[k];
                    m[i][n] -= slope[i] * d;
                }
            }
            for (std::size_t i = 0; i < n; ++i) m[i][i] += 1e-9 * (m[i][i] + 1);
            bool solved = true;
            for (std::size_t i = 0; i < n && solved; ++i) {
                std::size_t best = i;
                for (std::size_t k = i + 1; k < n; ++k) if (std::abs(m[k][i]) > std::abs(m[best][i])) best = k;
                std::swap(m[i], m[best]);
                if (std::abs(m[i][i]) < 1e-14) solved = false;
                for (std::size_t k = 0; k < n && solved; ++k) {
                    if (k == i) continue;
                    const double f = m[k][i] / m[i][i];
                    for (std::size_t j = i; j <= n; ++j) m[k][j] -= f * m[i][j];
                }
            }
            if (!solved) return;
            std::array<double, 7> by{};
            for (std::size_t i = 0; i < n; ++i) by[static_cast<std::size_t>(free[i])] = m[i][n] / m[i][i];
            const Surface3 next = changed(by);
            double after = 0;
            for (std::size_t c = 0; c < corners.size(); c += stride) after += next.distance(at(corners[c])) * next.distance(at(corners[c]));
            if (!(after < before)) return;
            s = next;
            if (after > before * 0.99) return;
        }
    }

    // Around the axis: how many different directions its corners stand in, and the widest step between two (without the
    // open side).
    bool turnsEnough(const Surface3& s, const std::vector<int>& triangles) const {
        const Vec3 x = across(s.axis), y = cross(s.axis, x);
        std::vector<double> angles;
        for (int p : cornersOf(triangles)) {
            const Vec3 out = at(p) - s.origin;
            const double u = dot(out, x), v = dot(out, y);
            if (std::hypot(u, v) > 5 * m_eps) angles.push_back(std::atan2(v, u));
        }
        std::sort(angles.begin(), angles.end());
        std::vector<double> ways;
        for (double a : angles) if (ways.empty() || a - ways.back() > 0.01) ways.push_back(a);
        if (ways.size() < 4) return false;
        // Steps that large are corners somebody drew, unless they go all the way round: a hole or a pin in coarse strips.
        double widest = ways.front() + 2 * kPi - ways.back(), second = 0;
        for (std::size_t i = 1; i < ways.size(); ++i) {
            const double step = ways[i] - ways[i - 1];
            if (step > widest) second = widest, widest = step;
            else second = std::max(second, step);
        }
        return second < kFineTurn || widest < kMostTurn;
    }

    // The same along the ring of a torus or from pole to pole of a sphere: one band of strips fits many of them.
    bool bowsEnough(const Surface3& s, const std::vector<int>& triangles) const {
        std::vector<double> angles;
        for (int p : cornersOf(triangles)) {
            const Vec3 out = at(p) - s.origin;
            const double along = dot(out, s.axis), away = length(out - s.axis * along) - (s.kind == Surface3::Kind::Torus ? s.radius : 0);
            angles.push_back(std::atan2(along, away));
        }
        std::sort(angles.begin(), angles.end());
        // Around the whole ring there is no first angle: from the widest gap on.
        double gap = angles.front() + 2 * kPi - angles.back(), from = angles.front();
        for (std::size_t i = 1; i < angles.size(); ++i) if (angles[i] - angles[i - 1] > gap) gap = angles[i] - angles[i - 1], from = angles[i];
        for (double& a : angles) if (a < from) a += 2 * kPi;
        std::sort(angles.begin(), angles.end());
        int ways = 0;
        double last = -10;
        for (double a : angles) if (a - last > 0.06) ++ways, last = a;
        return ways >= 3 && angles.back() - angles.front() > 0.25;
    }

    void keep(const Surface3& s, bool outward, const std::vector<int>& triangles) {
        const int patch = static_cast<int>(m_surfaces.size());
        m_surfaces.push_back(s);
        m_outward.push_back(outward);
        m_members.push_back(triangles);
        for (int t : triangles) tri(t).patch = patch;
    }

    // Grows a guess, fits it and grows it once more; kept when it is a round surface of its own.
    bool settle(Surface3 s, bool outward, const std::vector<int>& seeds) {
        std::vector<int> found = grow(seeds, s, outward, 3 * m_eps);
        if (found.size() < 4) found = grow(seeds, s, outward, 12 * m_eps);   // a rough guess
        // A guess from two strips is a little off: each fit reaches further round, and the next is the better for it.
        for (int round = 0; round < 12; ++round) {
            if (found.size() < 3) return false;
            refine(s, cornersOf(found));
            std::vector<int> more = grow(seeds, s, outward, 3 * m_eps);
            const bool grew = more.size() > found.size();
            found = std::move(more);
            if (!grew) break;
        }
        found = grow(seeds, s, outward, 1.5 * m_eps);
        if (found.size() < 3) return false;
        refine(s, cornersOf(found));
        found = grow(seeds, s, outward, m_eps);
        if (found.size() < 4 || !turnsEnough(s, found)) return false;
        if (s.kind == Surface3::Kind::Torus || s.kind == Surface3::Kind::Sphere) {
            if (!bowsEnough(s, found) || (s.kind == Surface3::Kind::Torus && s.radius < s.second - 3 * m_eps)) return false;
            if (s.kind == Surface3::Kind::Torus) s.radius = std::max(s.radius, s.second);
        }
        if (s.kind == Surface3::Kind::Torus && found.size() < 6) return false;
        if (s.kind == Surface3::Kind::Cylinder && (s.radius < 8 * m_eps || s.radius > 2000)) return false;
        if (s.kind == Surface3::Kind::Cone) {
            // One next to flat, or next to a cylinder, is that.
            double low = 1e300, high = -1e300;
            for (int p : cornersOf(found)) low = std::min(low, dot(at(p) - s.origin, s.axis)), high = std::max(high, dot(at(p) - s.origin, s.axis));
            if (s.second < 0.02 || s.second > 1.55 || high - low < 10 * m_eps) return false;
        }
        const std::vector<int> wider = grow(seeds, s, outward, m_eps, true);
        std::map<int, std::size_t> taken;
        for (int t : wider) if (tri(t).patch >= 0) ++taken[tri(t).patch];
        std::size_t sum = 0;
        bool few = true;
        for (const auto& [patch, count] : taken) sum += count, few = few && count * 4 <= m_members[static_cast<std::size_t>(patch)].size();
        const double wide = sum > 0 && few && sum * 4 <= wider.size() ? raggedShare(s, wider) : 2;
        found = grow(seeds, s, outward, m_eps);
        const double own = raggedShare(s, found);
        // Cut by other surfaces all around it, a surface of many corners is still one.
        const std::vector<int> corners = cornersOf(found);
        if (std::min(wide, own) > (m_ragged > 0.1 && corners.size() >= 14 && found.size() >= 12 ? 1.0 : m_ragged)) return false;
        if (wide < own) {
            found = wider;
            for (int t : found) if (tri(t).patch >= 0) std::erase(m_members[static_cast<std::size_t>(tri(t).patch)], t);
        }
        keep(s, outward, found);
        return true;
    }

    // How much of the bounds of what grew is not circles or straight lines of the surface. Strips picked out of some
    // other curved surface have ragged ones.
    double raggedShare(const Surface3& s, const std::vector<int>& triangles) {
        double good = 0, ragged = 0;   // m_seen still marks the triangles
        for (int t : triangles) for (int k = 0; k < 3; ++k) {
            const int h = t * 3 + k, g = besideHalf(h);
            if (g >= 0 && m_seen[static_cast<std::size_t>(g / 3)] == m_round) continue;
            double off = 0;
            curveOn(s, startOf(h), endOf(h), off);
            (off > 3 * m_eps ? ragged : good) += length(at(endOf(h)) - at(startOf(h)));
        }
        return good + ragged > 0 ? ragged / (good + ragged) : 0;
    }

    double m_ragged = 0;   // the share of ragged bound a round surface may have

    void roundSurfaces() {
        // Edges between two strips that turn a little, the longest first: along a cylinder or a cone they run straight
        // to its other end.
        std::vector<std::pair<double, int>> turns;
        for (int h = 0; h < static_cast<int>(m_triangles.size()) * 3; ++h) {
            const int g = besideHalf(h);
            if (g < h) continue;
            const Triangle &a = tri(h / 3), &b = tri(g / 3);
            if (a.colour != b.colour || sliver(a) || sliver(b)) continue;
            const double turn = std::acos(std::clamp(dot(a.normal, b.normal), -1.0, 1.0));
            if (turn > 0.005 && turn < kMostTurn) turns.push_back({-length(at(endOf(h)) - at(startOf(h))), h});
        }
        std::sort(turns.begin(), turns.end());
        // First those with clean bounds, so that a guess from a slanting edge does not take the strips of a real one apart;
        // then those cut by other round surfaces too.
        std::size_t ringed = 0;
        std::vector<int> tried(m_triangles.size(), -1);
        for (const double ragged : {0.03, 0.4}) {
            m_ragged = ragged;
            // Rounded edges and domes stand around the axis of a surface beside them; a round wire bends into a ring. They
            // are looked for at once, before their own strips are guessed at.
            const auto rings = [&] {
            for (; ringed < m_surfaces.size(); ++ringed) {
                const std::vector<int> members = m_members[ringed];
                for (int t : members) for (int h : tri(t).beside) {
                    if (h < 0 || tri(h / 3).patch >= 0 || tried[static_cast<std::size_t>(h / 3)] == static_cast<int>(ringed)) continue;
                    tried[static_cast<std::size_t>(h / 3)] = static_cast<int>(ringed);
                    if (!bendAt(m_surfaces[ringed], h)) ringAt(m_surfaces[ringed], h / 3);
                }
            }
            };
            for (const auto& [size, h] : turns) {
                const int g = besideHalf(h), t = h / 3, u = g / 3;
                if (tri(t).patch >= 0 || tri(u).patch >= 0) continue;
                if (cylinderAt(h, g) || coneAt(h, g)) rings();
            }
        }
    }

    // Where a cylinder runs smoothly into a rounded end, the strips next to the seam lie on both and the bound between
    // the two goes up and down between them: they go to the side that makes it shorter.
    void tidy() {
        for (int pass = 0; pass < 4; ++pass) {
            bool moved = false;
            std::vector<char> done(m_triangles.size(), 0);
            for (int first = 0; first < static_cast<int>(m_triangles.size()); ++first) {
                const int from = tri(first).patch;
                if (from < 0 || done[static_cast<std::size_t>(first)]) continue;
                for (int side = 0; side < 3; ++side) {
                    const int g = tri(first).beside[static_cast<std::size_t>(side)], to = g < 0 ? -1 : tri(g / 3).patch;
                    if (to < 0 || to == from || tri(g / 3).colour != tri(first).colour) continue;
                    const Surface3& target = m_surfaces[static_cast<std::size_t>(to)];
                    const bool outward = m_outward[static_cast<std::size_t>(to)];
                    if (!on(tri(first), target, outward, 1.5 * m_eps)) continue;
                    ++m_round;
                    std::vector<int> part{first};
                    m_seen[static_cast<std::size_t>(first)] = m_round;
                    double with = 0, against = 0;
                    for (std::size_t i = 0; i < part.size(); ++i) for (int k = 0; k < 3; ++k) {
                        const int h = part[i] * 3 + k, other = besideHalf(h);
                        if (other < 0) continue;
                        const int t = other / 3;
                        const double size = length(at(endOf(h)) - at(startOf(h)));
                        if (tri(t).patch == to) with += size;
                        if (tri(t).patch != from || m_seen[static_cast<std::size_t>(t)] == m_round) continue;
                        if (on(tri(t), target, outward, 1.5 * m_eps)) m_seen[static_cast<std::size_t>(t)] = m_round, part.push_back(t);
                        else against += size;
                    }
                    if (against == 0 || with <= against * 1.001 || part.size() * 2 > m_members[static_cast<std::size_t>(from)].size()) continue;
                    for (int t : part) tri(t).patch = to, done[static_cast<std::size_t>(t)] = 1;
                    std::erase_if(m_members[static_cast<std::size_t>(from)], [&](int t) { return tri(t).patch != from; });
                    auto& members = m_members[static_cast<std::size_t>(to)];
                    members.insert(members.end(), part.begin(), part.end());
                    moved = true;
                    break;
                }
            }
            if (!moved) return;
        }
    }

    bool cylinderAt(int h, int g) {
        const Vec3 from = at(startOf(h)), axis = unit(at(endOf(h)) - from), x = across(axis), y = cross(axis, x);
        const Vec3 one = at(tri(h / 3).v[static_cast<std::size_t>((h % 3 + 2) % 3)]) - from, two = at(tri(g / 3).v[static_cast<std::size_t>((g % 3 + 2) % 3)]) - from;
        double cx, cy, r;
        if (!circleThrough(dot(one, x), dot(one, y), 0, 0, dot(two, x), dot(two, y), cx, cy, r)) return false;
        Surface3 s;
        s.kind = Surface3::Kind::Cylinder;
        s.axis = axis;
        s.origin = from + x * cx + y * cy;
        s.radius = r;
        const Vec3 middle = (at(tri(h / 3).v[0]) + at(tri(h / 3).v[1]) + at(tri(h / 3).v[2])) * (1.0 / 3);
        return settle(s, dot(tri(h / 3).normal, s.normal(middle)) > 0, {h / 3, g / 3});
    }

    // The next strip after triangle `t` coming over half-edge `h`: over its edge that turns.
    int nextStrip(int half, int& edge) const {
        int from = half;
        for (int k = 0; k < 4; ++k) {
            const int t = from / 3;
            int flat = -1;
            for (int j = 1; j <= 2; ++j) {
                const int out = t * 3 + (from % 3 + j) % 3, other = besideHalf(out);
                if (other < 0 || tri(other / 3).colour != tri(t).colour || sliver(tri(other / 3))) continue;
                const double turn = std::acos(std::clamp(dot(tri(t).normal, tri(other / 3).normal), -1.0, 1.0));
                if (turn > 0.005 && turn < kMostTurn) {
                    edge = out;
                    return other / 3;
                }
                if (turn <= 0.005) flat = other;
            }
            if (flat < 0) return -1;
            from = flat;
        }
        return -1;
    }

    bool coneAt(int h, int g) {
        int edge = -1;
        const int third = nextStrip(g, edge);
        if (third < 0 || tri(third).patch >= 0) return false;
        const Vec3 a = tri(h / 3).normal, b = tri(g / 3).normal, c = tri(third).normal;
        const Vec3 turned = cross(a - b, b - c);
        if (length(turned) < 1e-5) return false;
        Surface3 s;
        s.kind = Surface3::Kind::Cone;
        s.axis = unit(turned);
        // The planes of the three strips meet in the apex.
        const Vec3 pa = at(startOf(h)), pc = at(startOf(edge));
        const double da = dot(a, pa), db = dot(b, pa), dc = dot(c, pc), det = dot(a, cross(b, c));
        if (std::abs(det) < 1e-9) return false;
        s.origin = (cross(b, c) * da + cross(c, a) * db + cross(a, b) * dc) * (1 / det);
        if (length(s.origin - pa) > 1e4) return false;
        if (dot(pa - s.origin, s.axis) < 0) s.axis = s.axis * -1;
        double sum = 0;
        int count = 0;
        for (int t : {h / 3, g / 3}) for (int p : tri(t).v) {
            const Vec3 out = at(p) - s.origin;
            const double along = dot(out, s.axis);
            if (length(out) < 1e-6) continue;
            sum += std::atan2(length(out - s.axis * along), along), ++count;
        }
        if (count == 0) return false;
        s.second = sum / count;
        const Vec3 middle = (at(tri(h / 3).v[0]) + at(tri(h / 3).v[1]) + at(tri(h / 3).v[2])) * (1.0 / 3);
        return settle(s, dot(tri(h / 3).normal, s.normal(middle)) > 0, {h / 3, g / 3});
    }

    // A ring or a sphere around the axis of `beside`, from triangle `t` on: seen from the side its corners lie on a circle.
    bool ringAt(const Surface3 beside, int t) {
        const auto side = [&](int p) {
            const Vec3 out = at(p) - beside.origin;
            const double along = dot(out, beside.axis);
            return std::pair{length(out - beside.axis * along), along};
        };
        // The corners of the triangles around: those of this surface and, past its ends, of others.
        std::vector<int> near{t};
        std::vector<std::pair<double, double>> profile;
        const auto apart = [&](std::pair<double, double> a, std::pair<double, double> b) { return std::hypot(a.first - b.first, a.second - b.second); };
        const auto note = [&](int which) {
            for (int p : tri(which).v) {
                const auto place = side(p);
                if (std::none_of(profile.begin(), profile.end(), [&](const auto& known) { return apart(known, place) < 8 * m_eps; })) profile.push_back(place);
            }
        };
        note(t);
        if (profile.size() < 2 || sliver(tri(t))) return false;   // all at one height around the axis: flat
        for (std::size_t i = 0; i < near.size() && near.size() < 48; ++i) {
            for (int h : tri(near[i]).beside) {
                if (h < 0 || tri(h / 3).patch >= 0 || tri(h / 3).colour != tri(t).colour || std::find(near.begin(), near.end(), h / 3) != near.end()) continue;
                if (dot(tri(h / 3).normal, tri(near[i]).normal) < std::cos(kMostTurn)) continue;
                near.push_back(h / 3);
                note(h / 3);
            }
        }
        const auto onCircle = [&] {
            // The circle through two corners of this triangle and the one that has the most others on it.
            double r0 = 0, z0 = 0, r = 0;
            std::size_t most = 0;
            for (std::size_t i = 2; i < profile.size(); ++i) {
                double x, y, size;
                if (!circleThrough(profile[0].first, profile[0].second, profile[1].first, profile[1].second, profile[i].first, profile[i].second, x, y, size) || size > 2000) continue;
                const std::size_t fits = static_cast<std::size_t>(std::count_if(profile.begin(), profile.end(), [&](const auto& place) { return std::abs(apart(place, {x, y}) - size) < 4 * m_eps; }));
                if (fits > most) most = fits, r0 = x, z0 = y, r = size;
            }
            if (most < 3) return false;
            Surface3 s;
            s.axis = beside.axis;
            s.origin = beside.origin + beside.axis * z0;
            if (std::abs(r0) < 0.5 * r) {   // no ring is that narrow; three corners near each other tell the middle only roughly
                s.kind = Surface3::Kind::Sphere;
                // With its middle on the axis two corners are enough.
                const auto [ra, za] = profile[0];
                const auto [rb, zb] = profile[1];
                if (std::abs(za - zb) < 4 * m_eps) return false;
                z0 = (rb * rb + zb * zb - ra * ra - za * za) / (2 * (zb - za));
                s.origin = beside.origin + beside.axis * z0;
                s.radius = r = std::hypot(ra, za - z0);
            } else {
                s.kind = Surface3::Kind::Torus;
                s.radius = r0;
                s.second = r;
            }
            if (r < 8 * m_eps || r > 2000) return false;
            // Better by all the corners around that are on it.
            std::vector<int> fitting;
            for (int p : cornersOf(near)) if (std::abs(s.distance(at(p))) < 5 * m_eps) fitting.push_back(p);
            if (fitting.size() > 4) refine(s, fitting);
            const auto facing = [&] {
                const Vec3 middle = (at(tri(t).v[0]) + at(tri(t).v[1]) + at(tri(t).v[2])) * (1.0 / 3);
                return dot(tri(t).normal, s.normal(middle)) > 0;
            };
            if (s.kind == Surface3::Kind::Torus && s.radius < 0.9 * s.second) return false;   // one that runs through itself
            return settle(s, facing(), {t});
        };
        if (onCircle()) return true;
        // On a straight line: a cone or a cylinder around the same axis.
        {
            const double dr = profile[1].first - profile[0].first, dz = profile[1].second - profile[0].second, size = std::hypot(dr, dz);
            const auto fits = std::count_if(profile.begin(), profile.end(), [&](const auto& place) {
                return std::abs((place.first - profile[0].first) * dz - (place.second - profile[0].second) * dr) / size < 4 * m_eps;
            });
            Surface3 s;
            s.axis = beside.axis;
            const Vec3 middle = (at(tri(t).v[0]) + at(tri(t).v[1]) + at(tri(t).v[2])) * (1.0 / 3);
            if (std::abs(dr) < 4 * m_eps) {
                s.kind = Surface3::Kind::Cylinder;
                s.origin = beside.origin;
                s.radius = profile[0].first;
            } else if (std::abs(dz) > 4 * m_eps) {
                s.kind = Surface3::Kind::Cone;
                s.origin = beside.origin + beside.axis * (profile[0].second - profile[0].first * dz / dr);
                if (dz / dr < 0) s.axis = s.axis * -1;
                s.second = std::atan2(std::abs(dr), std::abs(dz));
            }
            if (fits >= 2 && s.kind != Surface3::Kind::Plane && settle(s, dot(tri(t).normal, s.normal(middle)) > 0, {t})) return true;
        }
        return false;
    }

    // The bend of a round wire that goes on from the cylinder `beside`: `h` is a half-edge of its first triangle, on the
    // circle the wire ends in. The next circle of corners tells where it turns to.
    bool bendAt(const Surface3 beside, int h) {
        if (beside.kind != Surface3::Kind::Cylinder) return false;
        const auto alongOf = [&](int p) { return dot(at(p) - beside.origin, beside.axis); };
        const double z = alongOf(startOf(h));
        if (std::abs(alongOf(endOf(h)) - z) > 3 * m_eps) return false;
        // The corners the triangles around that circle reach on the far side.
        std::vector<int> ring{h / 3}, far;
        const auto onCircle = [&](int p) { return std::abs(alongOf(p) - z) < 3 * m_eps && std::abs(beside.distance(at(p))) < 3 * m_eps; };
        for (std::size_t i = 0; i < ring.size() && ring.size() < 400; ++i) {
            for (int p : tri(ring[i]).v) if (!onCircle(p) && std::find(far.begin(), far.end(), p) == far.end()) far.push_back(p);
            for (int g : tri(ring[i]).beside) {
                if (g < 0 || tri(g / 3).patch >= 0 || std::find(ring.begin(), ring.end(), g / 3) != ring.end()) continue;
                if (std::any_of(tri(g / 3).v.begin(), tri(g / 3).v.end(), onCircle)) ring.push_back(g / 3);
            }
        }
        if (far.size() < 5) return false;
        // Their middle, and the plane they lie in.
        Vec3 middle;
        for (int p : far) middle = middle + at(p) * (1.0 / static_cast<double>(far.size()));
        Vec3 normal;
        for (std::size_t i = 0; i < far.size(); ++i) for (std::size_t k = i + 1; k < far.size(); ++k) {
            Vec3 n = cross(at(far[i]) - middle, at(far[k]) - middle);
            if (dot(n, beside.axis) < 0) n = n * -1;
            normal = normal + n;
        }
        normal = unit(normal);
        const Vec3 start = beside.origin + beside.axis * z, turning = cross(beside.axis, normal);
        if (length(turning) < 1e-3) return false;
        Surface3 s;
        s.kind = Surface3::Kind::Torus;
        s.axis = unit(turning);
        s.second = beside.radius;
        // The middle of the ring lies square to the wire: as far from its start as from the next circle.
        const Vec3 out = cross(s.axis, beside.axis), step = middle - start;
        const double slope = 2 * dot(step, out);
        if (std::abs(slope) < 1e-9) return false;
        const double r = dot(step, step) / slope;
        s.origin = start + out * r;
        s.radius = std::abs(r);
        if (s.radius <= s.second + m_eps || s.radius > 2000) return false;
        const Vec3 at0 = (at(tri(h / 3).v[0]) + at(tri(h / 3).v[1]) + at(tri(h / 3).v[2])) * (1.0 / 3);
        m_axisTurns = true;
        const bool kept = settle(s, dot(tri(h / 3).normal, s.normal(at0)) > 0, {h / 3});
        m_axisTurns = false;
        return kept;
    }
    bool m_axisTurns = false;   // refine() may turn the axis of a ring too

    // ---- flat surfaces -------------------------------------------------------

    Surface3 planeOf(int t) const {
        Surface3 s;
        s.origin = at(tri(t).v[0]);
        s.axis = tri(t).normal;
        return s;
    }

    std::vector<int> m_wrong;     // patches that make no proper face, found by assemble()
    bool m_foldsApart = false;    // triangles of next to no width join a flat face only when they face its way

    bool crosses(const Surface3& s, const std::vector<std::vector<int>>& loops) const {
        const Vec3 x = across(s.axis), y = cross(s.axis, x);
        struct Line {
            double x0, y0, x1, y1;
            int from, to;
        };
        std::vector<Line> lines;
        for (const auto& loop : loops) for (int h : loop) {
            const Vec3 a = at(startOf(h)) - s.origin, b = at(endOf(h)) - s.origin;
            lines.push_back({dot(a, x), dot(a, y), dot(b, x), dot(b, y), startOf(h), endOf(h)});
        }
        if (lines.size() < 4) return false;
        std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return std::min(a.x0, a.x1) < std::min(b.x0, b.x1); });
        const auto side = [](const Line& l, double px, double py) { return (l.x1 - l.x0) * (py - l.y0) - (l.y1 - l.y0) * (px - l.x0); };
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const Line& a = lines[i];
            const double right = std::max(a.x0, a.x1), low = std::min(a.y0, a.y1), high = std::max(a.y0, a.y1);
            for (std::size_t k = i + 1; k < lines.size() && std::min(lines[k].x0, lines[k].x1) <= right; ++k) {
                const Line& b = lines[k];
                if (std::max(b.y0, b.y1) < low || std::min(b.y0, b.y1) > high) continue;
                if (a.from == b.to && a.to == b.from) return true;
                if (a.from == b.from || a.from == b.to || a.to == b.from || a.to == b.to) continue;
                if (side(a, b.x0, b.y0) * side(a, b.x1, b.y1) < 0 && side(b, a.x0, a.y0) * side(b, a.x1, a.y1) < 0) return true;
            }
        }
        return false;
    }

    // Where two corners of a round face touch in one point, the smaller goes, and so does what hung on it alone. Says
    // whether there were any.
    bool cutPinches(int patch) {
        std::map<int, std::vector<int>> around;   // the triangles at each point of the bound
        std::vector<int> members, firsts;
        for (int t = 0; t < static_cast<int>(m_triangles.size()); ++t) if (tri(t).patch == patch) members.push_back(t);
        const auto mine = [&](int h) { return h >= 0 && tri(h / 3).patch == patch; };
        for (int t : members) for (int k = 0; k < 3; ++k) if (!mine(tri(t).beside[static_cast<std::size_t>(k)])) firsts.push_back(startOf(t * 3 + k));
        std::sort(firsts.begin(), firsts.end());
        for (std::size_t i = 1; i < firsts.size(); ++i) if (firsts[i] == firsts[i - 1]) around[firsts[i]];
        if (around.empty()) return false;
        for (int t : members) for (int p : tri(t).v) if (const auto found = around.find(p); found != around.end()) found->second.push_back(t);
        for (const auto& [p, triangles] : around) {
            std::vector<std::vector<int>> fans;
            std::vector<int> open = triangles;
            while (!open.empty()) {
                std::vector<int> fan{open.back()};
                open.pop_back();
                for (std::size_t i = 0; i < fan.size(); ++i) for (int h : tri(fan[i]).beside) {
                    const auto next = h < 0 ? open.end() : std::find(open.begin(), open.end(), h / 3);
                    if (next != open.end()) fan.push_back(*next), open.erase(next);
                }
                fans.push_back(std::move(fan));
            }
            std::size_t widest = 0;
            const auto width = [&](const std::vector<int>& fan) {
                double sum = 0;
                for (int t : fan) sum += length(cross(at(tri(t).v[1]) - at(tri(t).v[0]), at(tri(t).v[2]) - at(tri(t).v[0])));
                return sum;
            };
            for (std::size_t f = 1; f < fans.size(); ++f) if (width(fans[f]) > width(fans[widest])) widest = f;
            for (std::size_t f = 0; f < fans.size(); ++f) if (f != widest) for (int t : fans[f]) tri(t).patch = -1;
        }
        // What is left hangs together, or is several faces.
        std::erase_if(members, [&](int t) { return tri(t).patch != patch; });
        const Surface3 surface = m_surfaces[static_cast<std::size_t>(patch)];
        const bool outward = m_outward[static_cast<std::size_t>(patch)];
        for (int first : members) {
            if (tri(first).patch != patch) continue;
            std::vector<int> part{first};
            tri(first).patch = -1;
            for (std::size_t i = 0; i < part.size(); ++i) for (int h : tri(part[i]).beside) {
                if (mine(h)) tri(h / 3).patch = -1, part.push_back(h / 3);
            }
            if (part.size() >= 4 && turnsEnough(surface, part)) keep(surface, outward, part);
        }
        return true;
    }

    // Whether a bound of a round face comes through one point twice, or through the tip of a cone.
    bool pinched(const Surface3& s, const std::vector<std::vector<int>>& loops) const {
        std::vector<int> points;
        for (const auto& loop : loops) for (int h : loop) points.push_back(startOf(h));
        std::sort(points.begin(), points.end());
        if (std::adjacent_find(points.begin(), points.end()) != points.end()) return true;
        return s.kind == Surface3::Kind::Cone && std::any_of(points.begin(), points.end(), [&](int p) { return length(at(p) - s.origin) < 10 * m_eps; });
    }

    // Moves an arc by next to nothing so that it runs exactly through its two ends.
    void fitEnds(Edge3& edge) const {
        const Vec3 a = at(edge.from), b = at(edge.to);
        Vec3 axis = edge.axis, centre = edge.centre;
        if (edge.from != edge.to) {
            const Vec3 chord = unit(b - a);
            axis = unit(axis - chord * dot(axis, chord));
            const double shift = (dot(b - centre, b - centre) - dot(a - centre, a - centre)) / (2 * length(b - a));
            centre = centre + chord * shift;
        }
        centre = centre + axis * dot(a - centre, axis);
        const double radius = length(a - centre);
        // Around the long way, a short chord would throw the far side off.
        const bool longWay = dot(cross(a - centre, b - centre), axis) < 0;
        if (dot(axis, edge.axis) < 0.99 || (longWay && length(centre - edge.centre) > 6 * m_eps) || std::abs(radius - edge.radius) > 0.05 * edge.radius) return;
        edge.axis = axis, edge.centre = centre, edge.radius = radius;
    }

    // The axis of a sphere is anybody's choice: one whose poles are far from the bound of the face.
    Vec3 clearAxis(const Surface3& s, const std::vector<std::vector<int>>& loops) const {
        const auto nearest = [&](Vec3 axis) {
            double most = 0;
            for (const auto& loop : loops) for (int h : loop) most = std::max(most, std::abs(dot(unit(at(startOf(h)) - s.origin), axis)));
            return most;
        };
        Vec3 best = s.axis;
        double least = nearest(best);
        if (least < 0.94) return best;   // 20 degrees
        for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) for (int z = 0; z <= 1; ++z) {
            if (x == 0 && y == 0 && z == 0) continue;
            const Vec3 axis = unit({static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)});
            if (const double here = nearest(axis); here < least - 0.02) least = here, best = axis;
        }
        return best;
    }

    // Whether the bound of a dome or of the tip of a cone, which runs right round the axis, is anything but a circle: such
    // a face holds the pole, and few programs get it right.
    bool raggedCap(const Surface3& s, const std::vector<std::vector<int>>& loops, const std::vector<Curve>& curves) const {
        if (s.kind != Surface3::Kind::Cone && s.kind != Surface3::Kind::Sphere) return false;
        const Vec3 x = across(s.axis), y = cross(s.axis, x);
        int around = 0;
        bool ragged = false;
        for (const auto& loop : loops) {
            double turn = 0;
            bool rough = false;
            for (int h : loop) {
                const Vec3 a = at(startOf(h)) - s.origin, b = at(endOf(h)) - s.origin;
                turn += std::remainder(std::atan2(dot(b, y), dot(b, x)) - std::atan2(dot(a, y), dot(a, x)), 2 * kPi);
                const Curve& c = curves[static_cast<std::size_t>(h)];
                rough = rough || !c.round || std::abs(dot(c.axis, s.axis)) < 0.999;
            }
            if (std::abs(turn) < 3) continue;
            ++around;
            ragged = ragged || rough;
        }
        return ragged && around == 1;
    }

    void flatSurfaces() {
        std::vector<int> order(m_triangles.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return tri(a).height > tri(b).height; });
        for (int t : order) {
            if (tri(t).patch >= 0) continue;
            const Surface3 s = planeOf(t);
            std::vector<int> found = grow({t}, s, true, m_eps);
            if (found.empty()) found = {t};
            keep(s, true, found);
        }
    }

    // ---- edges ---------------------------------------------------------------

    // The curve on a round surface between two corners of its bound that are neighbours in the mesh. `off` is how far a
    // straight line between them is from the surface.
    Curve curveOn(const Surface3& s, int from, int to, double& off) const {
        off = 0;
        Curve line;
        if (s.kind == Surface3::Kind::Plane) return line;
        const Vec3 a = at(from), b = at(to);
        const auto side = [&](Vec3 p) {
            const Vec3 out = p - s.origin;
            const double along = dot(out, s.axis);
            return std::pair{length(out - s.axis * along), along};
        };
        const auto [ra, za] = side(a);
        const auto [rb, zb] = side(b);
        const double slack = 3 * m_eps;
        if (std::abs(za - zb) < slack && std::abs(ra - rb) < slack && ra > slack) {
            Curve arc;
            arc.round = true;
            arc.axis = s.axis;
            arc.centre = s.origin + s.axis * ((za + zb) / 2);
            arc.radius = (ra + rb) / 2;
            return arc;
        }
        if (s.kind == Surface3::Kind::Sphere || s.kind == Surface3::Kind::Torus) {
            // Along a plane through the axis.
            const Vec3 ua = a - s.origin - s.axis * za, ub = b - s.origin - s.axis * zb;
            const Vec3 out = unit(ra > rb ? ua : ub), normal = cross(out, s.axis);
            if (std::abs(dot(ua, normal)) < slack && std::abs(dot(ub, normal)) < slack) {
                Curve arc;
                arc.round = true;
                arc.axis = normal;
                arc.centre = s.kind == Surface3::Kind::Sphere ? s.origin : s.origin + out * s.radius;
                arc.radius = s.kind == Surface3::Kind::Sphere ? s.radius : s.second;
                return arc;
            }
        }
        off = std::abs(s.distance((a + b) * 0.5));
        return line;
    }

    // Halfway along the short arc between two of its points.
    static Vec3 middleOf(const Curve& c, Vec3 a, Vec3 b) { return c.centre + unit((a - c.centre) + (b - c.centre)) * c.radius; }

    // A round surface whose bound is not one of its circles or straight lines is only as good as the chords of that bound:
    // with too much between them it stays as the strips it came in.
    void demote() {
        std::vector<char> bad(m_surfaces.size(), 0);
        std::vector<int> bounds(m_surfaces.size(), 0);
        for (int h = 0; h < static_cast<int>(m_triangles.size()) * 3; ++h) {
            const int p = tri(h / 3).patch, g = besideHalf(h);
            if (g >= 0 && tri(g / 3).patch == p) continue;
            ++bounds[static_cast<std::size_t>(p)];
            double off = 0;
            curveOn(m_surfaces[static_cast<std::size_t>(p)], startOf(h), endOf(h), off);
            if (off > kChordError) bad[static_cast<std::size_t>(p)] = 1;
        }
        bool any = false;
        for (std::size_t p = 0; p < bad.size(); ++p) {
            if (m_surfaces[p].kind != Surface3::Kind::Plane && bounds[p] == 0) bad[p] = 1;   // a whole ball has no edge to hang it on
            any = any || bad[p];
        }
        if (!any) return;
        for (Triangle& t : m_triangles) if (bad[static_cast<std::size_t>(t.patch)]) t.patch = -1;
        flatSurfaces();
    }

    SolidModel assemble() {
        SolidModel model;
        model.points = m_points;
        const int halves = static_cast<int>(m_triangles.size()) * 3;
        const auto patchOf = [&](int h) { return tri(h / 3).patch; };
        const auto bound = [&](int h) {
            const int g = besideHalf(h);
            return g < 0 || patchOf(g) != patchOf(h);
        };
        // The curve of each half-edge that bounds a patch, and whether the patch beside it has the same there.
        std::vector<Curve> curves(static_cast<std::size_t>(halves));
        std::vector<char> shared(static_cast<std::size_t>(halves), 0);
        std::vector<std::array<int, 3>> meeting(m_points.size(), {0, -1, -1});   // edges that end in a point: how many, and the first two
        for (int h = 0; h < halves; ++h) {
            if (!bound(h)) continue;
            const int g = besideHalf(h);
            if (g < 0 || h < g) {
                for (int p : {startOf(h), endOf(h)}) {
                    auto& list = meeting[static_cast<std::size_t>(p)];
                    if (list[0] < 2) list[static_cast<std::size_t>(list[0] + 1)] = h;
                    ++list[0];
                }
            }
            double off = 0;
            const Surface3& mine = m_surfaces[static_cast<std::size_t>(patchOf(h))];
            const Curve own = curveOn(mine, startOf(h), endOf(h), off);
            if (g < 0) {
                curves[static_cast<std::size_t>(h)] = own;
                continue;
            }
            if (g < h) continue;   // settled from the other side
            // Two faces share an edge when its curve lies on both. The round one that does is it; a facet of some other
            // curved surface takes the arc for its chord as long as that is next to nothing.
            const Vec3 a = at(startOf(h)), b = at(endOf(h));
            const Surface3& other = m_surfaces[static_cast<std::size_t>(patchOf(g))];
            const Curve theirs = curveOn(other, endOf(h), startOf(h), off);
            const double mineOff = own.round ? std::abs(other.distance(middleOf(own, a, b))) : 1e9, theirOff = theirs.round ? std::abs(mine.distance(middleOf(theirs, a, b))) : 1e9;
            const bool both = std::min(mineOff, theirOff) < 2 * kChordError || (!own.round && !theirs.round);
            const Curve& common = mineOff <= theirOff ? own : theirs;
            curves[static_cast<std::size_t>(h)] = both ? common : own;
            curves[static_cast<std::size_t>(g)] = both ? common : theirs;
            shared[static_cast<std::size_t>(h)] = shared[static_cast<std::size_t>(g)] = both;
            if (both) continue;
            // Two arcs too far apart to be one edge would leave the body open.
            for (int side : {h, g}) if (curves[static_cast<std::size_t>(side)].round) m_wrong.push_back(patchOf(side));
        }
        const auto undirected = [&](int h) { return besideHalf(h) >= 0 ? std::min(h, besideHalf(h)) : h; };
        // Whether the edge goes on over the point between two half-edges that follow each other in a bound.
        const auto goesOn = [&](int h, int next) {
            const Curve &a = curves[static_cast<std::size_t>(h)], &b = curves[static_cast<std::size_t>(next)];
            if (shared[static_cast<std::size_t>(h)] != shared[static_cast<std::size_t>(next)] || !a.same(b, m_eps)) return false;
            if (shared[static_cast<std::size_t>(h)]) {
                if (meeting[static_cast<std::size_t>(endOf(h))][0] != 2) return false;
                const int g = besideHalf(h), k = besideHalf(next);
                if (patchOf(g) != patchOf(k)) return false;
            }
            if (a.round) return true;
            const Vec3 p = at(startOf(h)), q = at(endOf(h)), r = at(endOf(next));
            const Vec3 one = unit(q - p), two = unit(r - q);
            const double bend = length(cross(one, two));
            return dot(one, two) > 0 && bend * std::min(length(q - p), length(r - q)) < m_eps && bend < 0.02;
        };
        // The bounds of each patch, run through its triangles from one half-edge to the next.
        std::vector<std::vector<std::vector<int>>> loops(m_surfaces.size());
        std::vector<char> used(static_cast<std::size_t>(halves), 0);
        for (int h = 0; h < halves; ++h) {
            if (!bound(h) || used[static_cast<std::size_t>(h)]) continue;
            std::vector<int> loop;
            for (int now = h; !used[static_cast<std::size_t>(now)];) {
                used[static_cast<std::size_t>(now)] = 1;
                loop.push_back(now);
                int next = now / 3 * 3 + (now % 3 + 1) % 3;
                for (int guard = 0; !bound(next) && guard < halves; ++guard) {
                    const int g = besideHalf(next);
                    next = g / 3 * 3 + (g % 3 + 1) % 3;
                }
                now = next;
            }
            loops[static_cast<std::size_t>(patchOf(h))].push_back(std::move(loop));
        }
        for (std::size_t p = 0; p < m_surfaces.size(); ++p) {
            const Surface3& s = m_surfaces[p];
            if (s.kind == Surface3::Kind::Plane ? crosses(s, loops[p]) : pinched(s, loops[p]) || raggedCap(s, loops[p], curves)) m_wrong.push_back(static_cast<int>(p));
        }
        std::vector<Face3> faces(m_surfaces.size());
        std::vector<char> whole(m_surfaces.size(), 1);     // all its edges are shared
        std::map<std::pair<int, int>, int> known;          // a shared edge by its first and last mesh edge
        for (std::size_t p = 0; p < m_surfaces.size(); ++p) {
            Face3& face = faces[p];
            face.surface = m_surfaces[p];
            face.outward = m_outward[p];
            if (face.surface.kind == Surface3::Kind::Sphere) face.surface.axis = clearAxis(m_surfaces[p], loops[p]);
            for (const std::vector<int>& loop : loops[p]) {
                const std::size_t n = loop.size();
                std::vector<std::size_t> starts;
                for (std::size_t i = 0; i < n; ++i) if (!goesOn(loop[(i + n - 1) % n], loop[i])) starts.push_back(i);
                const bool ring = starts.empty();
                if (ring) {
                    // A circle without a corner starts at its point with the lowest number, seen from both sides.
                    std::size_t lowest = 0;
                    for (std::size_t i = 1; i < n; ++i) if (startOf(loop[i]) < startOf(loop[lowest])) lowest = i;
                    starts.push_back(lowest);
                }
                std::vector<Face3::Use> uses;
                for (std::size_t k = 0; k < starts.size(); ++k) {
                    const std::size_t first = starts[k], count = ring ? n : (starts[(k + 1) % starts.size()] + n - first - 1) % n + 1;
                    const int begin = loop[first], last = loop[(first + count - 1) % n];
                    const bool both = shared[static_cast<std::size_t>(begin)];
                    if (!both) whole[p] = 0;
                    const std::pair<int, int> key = std::minmax(undirected(begin), undirected(last));
                    if (both) {
                        const auto found = known.find(key);
                        if (found != known.end() && model.edges[static_cast<std::size_t>(found->second)].from == endOf(last) && model.edges[static_cast<std::size_t>(found->second)].to == startOf(begin)) {
                            uses.push_back({found->second, false});
                            continue;
                        }
                    }
                    const Curve& curve = curves[static_cast<std::size_t>(begin)];
                    Edge3 edge;
                    edge.from = startOf(begin), edge.to = endOf(last);
                    edge.round = curve.round;
                    if (curve.round) {
                        edge.centre = curve.centre, edge.axis = curve.axis, edge.radius = curve.radius;
                        // Counterclockwise about its axis.
                        if (dot(cross(at(startOf(begin)) - curve.centre, at(endOf(begin)) - curve.centre), curve.axis) < 0) edge.axis = edge.axis * -1;
                        fitEnds(edge);
                    }
                    model.edges.push_back(edge);
                    if (both) known[key] = static_cast<int>(model.edges.size()) - 1;
                    uses.push_back({static_cast<int>(model.edges.size()) - 1, true});
                }
                face.loops.push_back(std::move(uses));
            }
            if (face.surface.kind == Surface3::Kind::Plane && face.loops.size() > 1) {
                // The outer bound first: the one that takes the most room.
                std::size_t outer = 0;
                double most = -1;
                for (std::size_t l = 0; l < loops[p].size(); ++l) {
                    Vec3 area;
                    for (int h : loops[p][l]) area = area + cross(at(startOf(h)) - face.surface.origin, at(endOf(h)) - face.surface.origin);
                    if (dot(area, face.surface.axis) > most) most = dot(area, face.surface.axis), outer = l;
                }
                std::swap(face.loops[0], face.loops[outer]);
            }
        }
        for (const Triangle& t : m_triangles) faces[static_cast<std::size_t>(t.patch)].colour = t.colour;

        // Bodies: what hangs together.
        std::vector<int> group(m_surfaces.size());
        std::iota(group.begin(), group.end(), 0);
        const std::function<int(int)> rootOf = [&](int i) {
            while (group[static_cast<std::size_t>(i)] != i) i = group[static_cast<std::size_t>(i)] = group[static_cast<std::size_t>(group[static_cast<std::size_t>(i)])];
            return i;
        };
        for (int h = 0; h < halves; ++h) {
            if (besideHalf(h) >= 0) group[static_cast<std::size_t>(rootOf(patchOf(h)))] = rootOf(patchOf(besideHalf(h)));
        }
        std::map<int, std::size_t> bodies;
        std::vector<double> room, skin;
        for (std::size_t p = 0; p < m_surfaces.size(); ++p) {
            if (loops[p].empty()) continue;
            const auto [place, isNew] = bodies.try_emplace(rootOf(static_cast<int>(p)), model.bodies.size());
            if (isNew) model.bodies.emplace_back(), model.bodies.back().closed = true, room.push_back(0), skin.push_back(0);
            Body3& body = model.bodies[place->second];
            body.closed = body.closed && whole[p];
            body.faces.push_back(std::move(faces[p]));
        }
        for (const Triangle& t : m_triangles) {
            const auto found = bodies.find(rootOf(t.patch));
            if (found == bodies.end()) continue;
            const Vec3 a = at(t.v[0]), b = at(t.v[1]), c = at(t.v[2]);
            room[found->second] += dot(a, cross(b, c)) / 6, skin[found->second] += length(cross(b - a, c - a)) / 2;
        }
        // A sheet with two sides holds nothing.
        for (std::size_t b = 0; b < model.bodies.size(); ++b) if (std::abs(room[b]) < skin[b] * m_eps) model.bodies[b].closed = false;
        // The walls of a hollow face into it: they belong to the smallest body around them.
        const auto boxOf = [&](const Body3& body) {
            Bounds3 box{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
            for (const Face3& face : body.faces) for (const auto& loop : face.loops) for (const Face3::Use& use : loop) {
                const Vec3 p = at(model.edges[static_cast<std::size_t>(use.edge)].from);
                box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z)};
                box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z)};
            }
            return box;
        };
        for (std::size_t b = 0; b < model.bodies.size(); ++b) {
            if (!model.bodies[b].closed || room[b] > 0) continue;
            const Bounds3 inner = boxOf(model.bodies[b]);
            double least = 1e300;
            for (std::size_t o = 0; o < model.bodies.size(); ++o) {
                if (!model.bodies[o].closed || room[o] <= 0 || room[o] >= least) continue;
                const Bounds3 outer = boxOf(model.bodies[o]);
                if (inner.min.x < outer.min.x || inner.min.y < outer.min.y || inner.min.z < outer.min.z || inner.max.x > outer.max.x || inner.max.y > outer.max.y || inner.max.z > outer.max.z) continue;
                least = room[o];
                model.bodies[b].hollowOf = static_cast<int>(o);
            }
            if (model.bodies[b].hollowOf < 0) model.bodies[b].closed = false;
        }
        return model;
    }
};

}  // namespace

double Surface3::distance(Vec3 p) const {
    const Vec3 out = p - origin;
    const double along = dot(out, axis), away = length(out - axis * along);
    switch (kind) {
        case Kind::Plane: return along;
        case Kind::Cylinder: return away - radius;
        case Kind::Cone: return away * std::cos(second) - along * std::sin(second);
        case Kind::Sphere: return length(out) - radius;
        case Kind::Torus: return std::hypot(away - radius, along) - second;
    }
    return 0;
}

Vec3 Surface3::normal(Vec3 p) const {
    const Vec3 out = p - origin;
    const double along = dot(out, axis);
    const Vec3 away = unit(out - axis * along);
    switch (kind) {
        case Kind::Plane: return axis;
        case Kind::Cylinder: return away;
        case Kind::Cone: return away * std::cos(second) - axis * std::sin(second);
        case Kind::Sphere: return unit(out);
        case Kind::Torus: return unit(out - away * radius);
    }
    return axis;
}

SolidModel findSurfaces(const Mesh3& mesh) { return Finder(mesh).run(); }

}  // namespace ctrleda::core
