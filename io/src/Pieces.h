// Lines of straight pieces and arcs, and how a thing is put on a sheet or a board.
#pragma once

#include <cmath>
#include <vector>

#include "TextBoard.h"
#include "ctrleda/core/Geometry.h"

namespace ctrleda::io {

struct Piece {   // of a line: straight, or round `centre` by `sweep` degrees
    core::Point a, b, centre;
    double sweep = 0;
    core::Point middle() const {
        if (sweep == 0) return {(a.x + b.x) / 2, (a.y + b.y) / 2};
        return core::Point(TextBoard::arc(a, centre, sweep / 2).back());
    }
    core::Coord bow() const { return sweep == 0 ? 0 : core::arcBow(a, b, middle()); }
};
inline std::vector<core::Point> runOf(const std::vector<Piece>& pieces) {
    std::vector<core::Point> run;
    for (const Piece& one : pieces) {
        if (run.empty()) run.push_back(one.a);
        if (one.sweep == 0) { if (run.back() != one.b) run.push_back(one.b); continue; }
        const std::vector<core::Point> round = TextBoard::arc(one.a, one.centre, one.sweep, &one.b);
        run.insert(run.end(), round.begin() + 1, round.end());
    }
    return run;
}

// A symbol put on a sheet or a board: mirrored about its origin, made larger, turned, moved.
struct Placed {
    core::Point origin, at;
    double scale = 1, turn = 0;
    bool mirror = false;

    core::Point operator()(core::Point p) const {
        double x = static_cast<double>(p.x - origin.x) * (mirror ? -scale : scale), y = static_cast<double>(p.y - origin.y) * scale;
        const double t = turn * 3.14159265358979323846 / 180, c = std::cos(t), s = std::sin(t);
        return {at.x + static_cast<core::Coord>(std::llround(x * c - y * s)), at.y + static_cast<core::Coord>(std::llround(x * s + y * c))};
    }
    Piece operator()(Piece p) const {
        p.a = (*this)(p.a), p.b = (*this)(p.b), p.centre = (*this)(p.centre);
        if (mirror) p.sweep = -p.sweep;
        return p;
    }
};

}  // namespace ctrleda::io
