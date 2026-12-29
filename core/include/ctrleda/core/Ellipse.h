#pragma once

#include <optional>
#include <vector>

#include "ctrleda/core/Geometry.h"

namespace ctrleda::core {

// An ellipse is kept as a closed polygon whose corners lie on it, at even steps of its parameter: everything that draws,
// cuts and checks polygons takes it as it is, and it can be told from its corners alone, wherever it was moved, turned
// or mirrored.
struct Ellipse {
    Point centre;
    double along = 0, across = 0;   // its two radii, in nanometres
    double angle = 0;               // degrees the first one is turned
    Point at(double degrees) const; // the point at this angle of its parameter: 0 at the end of the first radius
};
// Leaves the ellipse by 5 micrometres at most. Empty when a radius is not above 0.
std::vector<Point> ellipseOutline(const Ellipse& ellipse);
// The ellipse a polygon stands for; nothing when it is another shape. The longer radius comes first.
std::optional<Ellipse> ellipseOf(const std::vector<Point>& ring);

// A part of an ellipse, from one angle of its parameter to another (counter-clockwise), as arcs of circles that touch it
// at both ends and in the middle.
struct EllipsePiece {
    Point a, b;
    Coord bow = 0;    // as of any arc: positive to the left of the way from a to b; 0: straight
    Point middle;     // the point of the ellipse between them
};
std::vector<EllipsePiece> ellipseArcs(const Ellipse& ellipse, double from, double to);

// The nearest crossing of a polar grid: rings `ring` apart round `origin`, rays `degrees` apart.
Point onPolarGrid(Point point, Point origin, Coord ring, double degrees);

}  // namespace ctrleda::core
