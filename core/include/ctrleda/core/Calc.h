#pragma once

// The sums a board designer does on the side: how wide a track must be for a current, and the
// impedance of a track over a plane. All lengths in millimetres, as numbers - these are estimates
// by the usual formulas, not field solutions.

#include <algorithm>
#include <cmath>
#include <complex>
#include <utility>

namespace ctrleda::core::calc {

// IPC-2221: I = k * dT^0.44 * A^0.725, A in square mils, k 0.048 on an outer layer and 0.024 inside.
// The width of a track that carries the current with the given rise of temperature.
inline double trackWidth(double amperes, double riseC, double copperMm, bool outer) {
    if (amperes <= 0 || riseC <= 0 || copperMm <= 0) return 0;
    const double area = std::pow(amperes / ((outer ? 0.048 : 0.024) * std::pow(riseC, 0.44)), 1 / 0.725);  // mil^2
    return area / (copperMm / 0.0254) * 0.0254;
}

// The current a track of the given width carries with that rise.
inline double trackCurrent(double widthMm, double riseC, double copperMm, bool outer) {
    if (widthMm <= 0 || riseC <= 0 || copperMm <= 0) return 0;
    const double area = (widthMm / 0.0254) * (copperMm / 0.0254);
    return (outer ? 0.048 : 0.024) * std::pow(riseC, 0.44) * std::pow(area, 0.725);
}

// The resistance of a track in ohms at 20 degrees: copper has 1.72e-8 ohm metres.
inline double trackResistance(double widthMm, double lengthMm, double copperMm) {
    if (widthMm <= 0 || copperMm <= 0) return 0;
    return 1.72e-8 * (lengthMm / 1000) / ((widthMm / 1000) * (copperMm / 1000));
}

// A via carries its current through the copper plated onto the wall of its hole: a tube of the
// drill's diameter and the plating's thickness. Its cross-section in square millimetres.
inline double viaArea(double drillMm, double platingMm) {
    if (drillMm <= 0 || platingMm <= 0) return 0;
    return 3.14159265358979323846 * (drillMm + platingMm) * platingMm;
}

// The current one via carries with the given rise of temperature: IPC-2221 for an outer conductor
// of the tube's cross-section. An estimate on the safe side - the pads and planes around cool a via.
inline double viaCurrent(double drillMm, double platingMm, double riseC) {
    const double area = viaArea(drillMm, platingMm) / (0.0254 * 0.0254);  // mil^2
    if (area <= 0 || riseC <= 0) return 0;
    return 0.048 * std::pow(riseC, 0.44) * std::pow(area, 0.725);
}

// The resistance of a via through a board of the given thickness, in ohms at 20 degrees.
inline double viaResistance(double drillMm, double platingMm, double boardMm) {
    const double area = viaArea(drillMm, platingMm);
    return area > 0 ? 1.72e-8 * (boardMm / 1000) / (area * 1e-6) : 0;
}

// A track on an outer layer over a plane (microstrip), by Hammerstad; the thickness of the copper
// widens the track a little. Height is the dielectric between the track and the plane.
inline double microstrip(double widthMm, double heightMm, double copperMm, double er) {
    if (widthMm <= 0 || heightMm <= 0 || er < 1) return 0;
    const double pi = 3.14159265358979323846;
    double w = widthMm;
    if (copperMm > 0) w += copperMm / pi * (1 + std::log(2 * heightMm / copperMm));
    const double u = w / heightMm;
    if (u <= 1) {
        const double eff = (er + 1) / 2 + (er - 1) / 2 * (1 / std::sqrt(1 + 12 / u) + 0.04 * (1 - u) * (1 - u));
        return 60 / std::sqrt(eff) * std::log(8 / u + u / 4);
    }
    const double eff = (er + 1) / 2 + (er - 1) / 2 / std::sqrt(1 + 12 / u);
    return 120 * pi / (std::sqrt(eff) * (u + 1.393 + 0.667 * std::log(u + 1.444)));
}

// The complete elliptic integral of the first kind, by the arithmetic-geometric mean.
inline double ellipticK(double k) {
    if (k < 0 || k >= 1) return 0;
    double a = 1, b = std::sqrt(1 - k * k);
    for (int i = 0; i < 40 && std::abs(a - b) > 1e-15 * a; ++i) {
        const double mean = (a + b) / 2;
        b = std::sqrt(a * b);
        a = mean;
    }
    return 3.14159265358979323846 / (2 * a);
}

// A track on an outer layer with ground poured on both sides of it, the gap away, over a plane
// (coplanar waveguide with ground), by the conformal mapping of Ghione and Naldi. The walls of the copper
// facing each other over the gaps are counted as plates in air, a third more for the field round their edges.
// Ground beside a track can only take impedance away, so with a wide gap, where the mapping reads too high, it
// is that of the microstrip. Within 3 % of field solutions for gaps up to the height and copper of 0 to 70 um.
inline double coplanar(double widthMm, double gapMm, double heightMm, double copperMm, double er) {
    if (widthMm <= 0 || gapMm <= 0 || heightMm <= 0 || er < 1) return 0;
    const double pi = 3.14159265358979323846;
    const double a = widthMm, b = widthMm + 2 * gapMm;   // the track, and from ground to ground
    const auto ratio = [](double k) { return ellipticK(k) / ellipticK(std::sqrt(1 - k * k)); };
    // tanh / tanh runs to 1 for tracks wide against the board's thickness: kept off it, where K has no value.
    const double under = std::min(std::tanh(pi * a / (4 * heightMm)) / std::tanh(pi * b / (4 * heightMm)), 1 - 1e-12);
    const double air = ratio(a / b) + 1.3 * std::max(0.0, copperMm) / gapMm, filled = ratio(under);
    return std::min(60 * pi / std::sqrt((air + er * filled) * (air + filled)), microstrip(widthMm, heightMm, copperMm, er));
}

// A track in the middle between two planes (stripline), IPC-2141; height is the whole distance
// between the planes.
inline double stripline(double widthMm, double betweenMm, double copperMm, double er) {
    if (widthMm <= 0 || betweenMm <= 0 || er < 1) return 0;
    return 60 / std::sqrt(er) * std::log(4 * betweenMm / (0.67 * 3.14159265358979323846 * (0.8 * widthMm + copperMm)));
}

// A track between two planes but nearer to one of them, IPC-2141: the dielectric to the nearer plane
// and to the farther one. In the middle it gives what stripline() gives.
inline double asymmetricStripline(double widthMm, double nearMm, double farMm, double copperMm, double er) {
    if (nearMm > farMm) std::swap(nearMm, farMm);
    if (widthMm <= 0 || nearMm <= 0 || er < 1) return 0;
    return 80 / std::sqrt(er) * std::log(1.9 * (2 * nearMm + copperMm) / (0.8 * widthMm + copperMm)) * (1 - nearMm / (4 * farMm));
}

// A pair of such tracks, edge to edge the gap apart: the differential impedance from the single one.
inline double differentialMicrostrip(double single, double gapMm, double heightMm) {
    return heightMm > 0 ? 2 * single * (1 - 0.48 * std::exp(-0.96 * gapMm / heightMm)) : 0;
}
inline double differentialStripline(double single, double gapMm, double betweenMm) {
    return betweenMm > 0 ? 2 * single * (1 - 0.347 * std::exp(-2.9 * gapMm / betweenMm)) : 0;
}

// Two such tracks over a plane with ground poured on the outer side of both, the ground gap away: driven against
// each other the middle between them is at rest, so half of the pair is a strip between two grounds, in the air
// a quarter of the plane and in the board a half-open slab; both are mapped onto a straight line (x^2, and
// sinh^2 in the board). The walls of the copper count as in coplanar(). Within 3 % of field solutions for ground
// gaps up to twice the height and copper of 0 to 70 um.
inline double differentialCoplanar(double widthMm, double pairGapMm, double groundGapMm, double heightMm, double copperMm, double er) {
    if (widthMm <= 0 || pairGapMm <= 0 || groundGapMm <= 0 || heightMm <= 0 || er < 1) return 0;
    const double pi = 3.14159265358979323846;
    const double inner = pairGapMm / 2, outer = inner + widthMm, ground = outer + groundGapMm;
    // A strip from t1 to t2 on the edge of a half plane, ground left of 0 and right of t3: with the ratios to t3.
    const auto part = [](double t1, double t2) {
        const double square = std::clamp((t2 - t1) / ((1 - t1) * t2), 1e-12, 1 - 1e-12);
        return ellipticK(std::sqrt(square)) / ellipticK(std::sqrt(1 - square));
    };
    // sinh(x) / sinh(y) without the size of either: a track wide against the board would run over.
    const auto sinhRatio = [&](double x, double y) {
        const double a = pi * x / (2 * heightMm), b = pi * y / (2 * heightMm);
        return std::exp(a - b) * (1 - std::exp(-2 * a)) / (1 - std::exp(-2 * b));
    };
    const auto squared = [](double x) { return x * x; };
    const double t = std::max(0.0, copperMm);
    const double air = part(squared(inner / ground), squared(outer / ground)) + 1.3 * t / groundGapMm + 1.3 * 2 * t / pairGapMm;
    const double filled = part(squared(sinhRatio(inner, ground)), squared(sinhRatio(outer, ground)));
    return std::min(2 * 376.730 / std::sqrt((air + er * filled) * (air + filled)), 2 * coplanar(widthMm, groundGapMm, heightMm, copperMm, er));
}

// The permittivity of a dielectric over the frequency, after Djordjevic and Sarkar ("Wideband frequency-domain
// characterization of FR-4 and time-domain causality", 2001): from the permittivity and the loss tangent the datasheet
// says at one frequency, with losses about the same from 1 kHz to 1 THz. The imaginary part is what is lost, below 0.
// Without a loss, or without a frequency they were measured at, both stay as they are.
inline std::complex<double> permittivityAt(double er, double lossTangent, double measuredHz, double frequencyHz) {
    if (lossTangent <= 0 || measuredHz <= 0 || frequencyHz <= 0) return {er, -er * std::max(0.0, lossTangent)};
    static constexpr double low = 1e3, high = 1e12;
    const auto part = [](double f) { f = std::max(low, std::min(f, high)); return std::log(std::complex<double>(high, f) / std::complex<double>(low, f)); };
    const std::complex<double> there = part(measuredHz);
    const double slope = -lossTangent * er / there.imag();
    return er + slope * (part(frequencyHz) - there) - std::complex<double>(0, lossTangent * er);
}

// How deep a current runs into copper at a frequency, in millimetres.
inline double skinDepth(double frequencyHz) { return frequencyHz > 0 ? 1000 * std::sqrt(1.72e-8 / (3.14159265358979323846 * frequencyHz * 4e-7 * 3.14159265358979323846)) : 1e9; }
// The resistance of a square of copper that thick at a frequency, in ohms.
inline double sheetResistance(double copperMm, double frequencyHz) { return 1.72e-8 / (std::max(1e-6, std::min(copperMm > 0 ? copperMm : 1e9, skinDepth(frequencyHz))) / 1000); }

// The effective permittivity of a microstrip: part of its field is in the air over it. With a frequency the field draws
// into the board the more the higher it is, after Kirschning and Jansen.
inline double microstripPermittivity(double widthMm, double heightMm, double er, double frequencyHz = 0) {
    if (widthMm <= 0 || heightMm <= 0 || er < 1) return 0;
    const double u = widthMm / heightMm;
    double eff = (er + 1) / 2 + (er - 1) / 2 / std::sqrt(1 + 12 / u);
    if (u < 1) eff += (er - 1) / 2 * 0.04 * (1 - u) * (1 - u);
    if (frequencyHz <= 0) return eff;
    const double fh = frequencyHz / 1e9 * heightMm;   // GHz mm
    const double p1 = 0.27488 + u * (0.6315 + 0.525 / std::pow(1 + 0.0157 * fh, 20)) - 0.065683 * std::exp(-8.7513 * u);
    const double p2 = 0.33622 * (1 - std::exp(-0.03442 * er));
    const double p3 = 0.0363 * std::exp(-4.6 * u) * (1 - std::exp(-std::pow(fh / 38.7, 4.97)));
    const double p4 = 1 + 2.751 * (1 - std::exp(-std::pow(er / 15.916, 8)));
    return er - (er - eff) / (1 + p1 * p2 * std::pow((0.1844 + p3 * p4) * fh, 1.5763));
}

// What a track loses on a metre, in decibels: in the copper (smooth copper; a rough one loses more) and in the dielectric.
struct Losses {
    double copper = 0, dielectric = 0;
    double all() const { return copper + dielectric; }
};
// A microstrip, the copper after Hammerstad and Jensen.
inline Losses microstripLosses(double widthMm, double heightMm, double copperMm, double er, double lossTangent, double frequencyHz) {
    Losses losses;
    const double eff = microstripPermittivity(widthMm, heightMm, er, frequencyHz), air = microstrip(widthMm, heightMm, copperMm, 1);
    if (eff <= 0 || air <= 0 || frequencyHz <= 0) return losses;
    const double crowd = std::exp(-1.2 * std::pow(air / 376.730, 0.7));   // the current stands at the edges
    losses.copper = 8.685889638 * std::sqrt(eff) * sheetResistance(copperMm, frequencyHz) * crowd / (air * widthMm / 1000);
    if (er > 1) losses.dielectric = 8.685889638 * 3.14159265358979323846 * frequencyHz / 299792458.0 * er / std::sqrt(eff) * (eff - 1) / (er - 1) * lossTangent;
    return losses;
}
// A stripline, after Cohn's rule for the copper as in Pozar's book.
inline Losses striplineLosses(double widthMm, double betweenMm, double copperMm, double er, double lossTangent, double frequencyHz) {
    Losses losses;
    const double ohms = stripline(widthMm, betweenMm, copperMm, er), pi = 3.14159265358979323846;
    if (ohms <= 0 || frequencyHz <= 0) return losses;
    const double w = widthMm / 1000, b = betweenMm / 1000, t = std::clamp(copperMm, 0.001, betweenMm / 2) / 1000, rs = sheetResistance(copperMm, frequencyHz);
    const double a = std::sqrt(er) * ohms < 120
        ? 2.7e-3 * rs * er * ohms / (30 * pi * (b - t)) * (1 + 2 * w / (b - t) + (b + t) / (pi * (b - t)) * std::log((2 * b - t) / t))
        : 0.16 * rs / (ohms * b) * (1 + b / (0.5 * w + 0.7 * t) * (0.5 + 0.414 * t / w + std::log(4 * pi * w / t) / (2 * pi)));
    losses.copper = 8.685889638 * a;
    losses.dielectric = 8.685889638 * pi * frequencyHz / 299792458.0 * std::sqrt(er) * lossTangent;
    return losses;
}

}  // namespace ctrleda::core::calc
