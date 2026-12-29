#include "ctrleda/core/Ellipse.h"

#include <algorithm>
#include <cmath>

#include "ctrleda/core/Schematic.h"

namespace ctrleda::core {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

Point Ellipse::at(double degrees) const {
    // Exact at the four ends of the radii.
    const double quarter = std::round(degrees / 90);
    double c = std::cos(degrees * kPi / 180), s = std::sin(degrees * kPi / 180);
    if (std::abs(degrees - quarter * 90) < 1e-9) c = std::round(c), s = std::round(s);
    const double turnC = std::cos(angle * kPi / 180), turnS = std::sin(angle * kPi / 180);
    return {centre.x + static_cast<Coord>(std::llround(along * c * turnC - across * s * turnS)), centre.y + static_cast<Coord>(std::llround(along * c * turnS + across * s * turnC))};
}

std::vector<Point> ellipseOutline(const Ellipse& ellipse) {
    if (ellipse.along <= 0 || ellipse.across <= 0) return {};
    // As a circle of the longer radius: a chord of the ellipse leaves it by less.
    const double radius = std::max(ellipse.along, ellipse.across);
    const double step = 2 * std::acos(std::max(0.0, 1 - 5'000 / std::max(radius, 5'000.0)));
    const int quarter = std::clamp(static_cast<int>(std::ceil(kPi / 2 / step)), 12, 180);
    std::vector<Point> ring;
    for (int i = 0; i < 4 * quarter; ++i) ring.push_back(ellipse.at(90.0 * i / quarter));
    return ring;
}

std::optional<Ellipse> ellipseOf(const std::vector<Point>& ring) {
    const std::size_t count = ring.size();
    if (count < 36 || count % 4 != 0) return std::nullopt;
    const auto half = [](Point a, Point b) { return Vec2{(static_cast<double>(a.x) + static_cast<double>(b.x)) / 2, (static_cast<double>(a.y) + static_cast<double>(b.y)) / 2}; };
    const Vec2 middle = half(ring[0], ring[count / 2]);
    const Vec2 u{static_cast<double>(ring[0].x) - middle.x, static_cast<double>(ring[0].y) - middle.y};
    const Vec2 v{static_cast<double>(ring[count / 4].x) - middle.x, static_cast<double>(ring[count / 4].y) - middle.y};
    const double long_ = std::hypot(u.x, u.y), wide = std::hypot(v.x, v.y);
    // A few roundings of moving and turning are allowed for.
    if (long_ < 100 || wide < 100 || std::abs(u.x * v.x + u.y * v.y) > 20 * (long_ + wide)) return std::nullopt;
    for (std::size_t i = 0; i < count; ++i) {
        const double t = 2 * kPi * static_cast<double>(i) / static_cast<double>(count);
        const double x = middle.x + u.x * std::cos(t) + v.x * std::sin(t), y = middle.y + u.y * std::cos(t) + v.y * std::sin(t);
        if (std::abs(x - static_cast<double>(ring[i].x)) > 20 || std::abs(y - static_cast<double>(ring[i].y)) > 20) return std::nullopt;
    }
    Ellipse found;
    found.centre = {static_cast<Coord>(std::llround(middle.x)), static_cast<Coord>(std::llround(middle.y))};
    const bool first = long_ >= wide;
    const Vec2 axis = first ? u : v;
    found.along = first ? long_ : wide, found.across = first ? wide : long_;
    // An axis has two ends: the angle is from 0 to 180.
    double angle = std::atan2(axis.y, axis.x) * 180 / kPi;
    if (angle < 0) angle += 180;
    if (angle > 180 - 1e-6 || angle < 1e-6) angle = 0;
    found.angle = angle;
    return found;
}

std::vector<EllipsePiece> ellipseArcs(const Ellipse& ellipse, double from, double to) {
    std::vector<EllipsePiece> pieces;
    if (ellipse.along <= 0 || ellipse.across <= 0) return pieces;
    double sweep = std::fmod(to - from, 360);
    if (sweep <= 1e-9) sweep += 360;
    // Finer where the ellipse is flat.
    const double flat = std::max(ellipse.along, ellipse.across) / std::min(ellipse.along, ellipse.across);
    const int count = std::clamp(static_cast<int>(std::ceil(sweep / 15 * std::min(4.0, std::sqrt(flat)))), 1, 96);
    for (int i = 0; i < count; ++i) {
        const double a = from + sweep * i / count, b = from + sweep * (i + 1) / count;
        EllipsePiece piece{ellipse.at(a), ellipse.at(b), 0, ellipse.at((a + b) / 2)};
        if (piece.a == piece.b) continue;
        piece.bow = arcBow(piece.a, piece.b, piece.middle);
        pieces.push_back(piece);
    }
    return pieces;
}

Point onPolarGrid(Point point, Point origin, Coord ring, double degrees) {
    if (ring <= 0 || degrees <= 0) return point;
    const double x = static_cast<double>(point.x - origin.x), y = static_cast<double>(point.y - origin.y);
    const double radius = std::round(std::hypot(x, y) / static_cast<double>(ring)) * static_cast<double>(ring);
    if (radius == 0) return origin;
    const double angle = std::round(std::atan2(y, x) * 180 / kPi / degrees) * degrees;
    const Ellipse circle{origin, radius, radius, 0};
    return circle.at(angle);
}

}  // namespace ctrleda::core
