#pragma once

#include <string>
#include <vector>

#include "ctrleda/core/Schematic.h"
#include "ctrleda/core/Smith.h"
#include "ctrleda/io/Simulation.h"

namespace ctrleda::io {

// What is drawn on a Smith chart: a curve of reflections (over the frequency, or on the way through a part), or one point.
struct SmithCurve {
    std::string name;
    std::vector<core::smith::Complex> gammas;
    std::vector<double> frequencies = {};   // of each point, Hz; empty when it is no curve over the frequency
    std::string colour = {};                // "#rrggbb"; empty: one after the other
    bool dots = false;                      // a dot on each point (a single point always has one)
};

// The lines of the chart: circles of the same resistance and arcs of the same reactance, of a normalized impedance.
// In the plane of the reflection, x to the right and y up; whatever lies outside of the circle of 1 is not drawn.
struct SmithCircle {
    double x = 0, y = 0, radius = 0;
    double value = 0;        // the resistance, or the reactance with its sign
    bool reactance = false;
    double labelX = 0, labelY = 0;
};
const std::vector<SmithCircle>& smithGrid();

// The chart as a picture. `admittance`: the lines of the admittance as well.
std::string smithSvg(const std::vector<SmithCurve>& curves, double reference = 50, bool admittance = false, const std::string& title = {});

// A simulation over the frequency (AC) as impedances: for each voltage source with its current (i(V1)) and the voltages
// of its pins among the results, what it looks into. As reflections against `reference`, one port each.
std::vector<std::pair<std::string, core::smith::Parameters>> sourceImpedances(const core::Schematic& schematic, const SimResult& result, double reference = 50);

}  // namespace ctrleda::io
