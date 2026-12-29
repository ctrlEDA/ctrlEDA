#pragma once

#include <complex>
#include <string>
#include <vector>

namespace ctrleda::core::smith {

// Reflections on a line of the reference impedance, and what turns one impedance into another: the sums behind a Smith
// chart. Impedances in ohms, frequencies in hertz.
using Complex = std::complex<double>;

Complex gammaOf(Complex impedance, double reference);
Complex impedanceOf(Complex gamma, double reference);   // very large where the reflection is 1
double vswr(Complex gamma);          // infinite for a whole reflection
double returnLoss(Complex gamma);    // dB, above 0

// One step from the load towards the source.
struct Part {
    enum class Kind { SeriesR, SeriesL, SeriesC, ShuntR, ShuntL, ShuntC, Line, OpenStub, ShortStub };
    Kind kind = Kind::SeriesL;
    double value = 0;        // ohms, henries, farads; of a line and a stub: its length in millimetres
    double ohms = 50;        // of a line and a stub: its impedance
    double delay = 6;        // ... picoseconds for a millimetre
    double loss = 0;         // ... decibels for a metre
    bool operator==(const Part&) const = default;
};
const char* kindName(Part::Kind kind);                        // "series_l", "line", ...
bool kindNamed(const std::string& name, Part::Kind& kind);
bool isLine(Part::Kind kind);
// The impedance seen in front of the part, `share` of it only (0 to 1): what a chart draws as an arc.
Complex through(const Part& part, Complex load, double frequency, double share = 1);
Complex through(const std::vector<Part>& parts, Complex load, double frequency);
// The reflection on the way through one part, from its load to its front.
std::vector<Complex> way(const Part& part, Complex load, double frequency, double reference, int steps = 48);

// Every way to match a load to a source of real impedance with two parts without loss, a coil or a capacitor each; one
// part where the other would be nothing. Empty when the load takes no power (no resistance).
std::vector<std::vector<Part>> matches(Complex load, double source, double frequency);

// The numbers of a Touchstone file (.s1p, .s2p, ...): reflections and transmissions over the frequency.
struct Parameters {
    int ports = 1;
    double reference = 50;
    std::vector<double> frequencies;
    std::vector<std::vector<Complex>> values;   // of each frequency: S11, S12, ... row by row
    Complex at(std::size_t index, int to, int from) const { return values[index][static_cast<std::size_t>((to - 1) * ports + from - 1)]; }
    // Between two frequencies in a straight line; the first or the last one outside of them.
    Complex between(double frequency, int to, int from) const;
};
// `ports` from the ending of the name of the file; 0: told from the first line of numbers. Throws std::runtime_error
// with the reason when it cannot be read.
Parameters readTouchstone(const std::string& text, int ports = 0);
int portsOfName(const std::string& fileName);   // 2 for "x.s2p", 0 for other names

}  // namespace ctrleda::core::smith
