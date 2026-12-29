#include "ctrleda/core/Smith.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace ctrleda::core::smith {

namespace {
constexpr double kPi = 3.14159265358979323846;
const Complex kJ{0, 1};
constexpr double kHuge = 1e12;   // ohms: an open end

Complex over(Complex one, Complex other) { return std::abs(other) < 1e-300 ? Complex{kHuge, 0} : one / other; }
Complex beside(Complex a, Complex b) {   // in parallel
    if (std::abs(a) >= kHuge) return b;
    if (std::abs(b) >= kHuge) return a;
    return over(a * b, a + b);
}
}  // namespace

Complex gammaOf(Complex impedance, double reference) {
    if (std::abs(impedance) >= kHuge) return {1, 0};
    return over(impedance - reference, impedance + reference);
}
Complex impedanceOf(Complex gamma, double reference) {
    const Complex rest = 1.0 - gamma;
    if (std::abs(rest) < 1e-12) return {kHuge, 0};
    return reference * (1.0 + gamma) / rest;
}
double vswr(Complex gamma) {
    const double size = std::abs(gamma);
    return size >= 1 ? std::numeric_limits<double>::infinity() : (1 + size) / (1 - size);
}
double returnLoss(Complex gamma) {
    const double size = std::abs(gamma);
    return size <= 0 ? std::numeric_limits<double>::infinity() : -20 * std::log10(size);
}

static constexpr std::array<const char*, 9> kKinds = {"series_r", "series_l", "series_c", "shunt_r", "shunt_l", "shunt_c", "line", "open_stub", "short_stub"};
const char* kindName(Part::Kind kind) { return kKinds[static_cast<std::size_t>(kind)]; }
bool kindNamed(const std::string& name, Part::Kind& kind) {
    const auto found = std::find(kKinds.begin(), kKinds.end(), name);
    if (found == kKinds.end()) return false;
    kind = static_cast<Part::Kind>(found - kKinds.begin());
    return true;
}
bool isLine(Part::Kind kind) { return kind == Part::Kind::Line || kind == Part::Kind::OpenStub || kind == Part::Kind::ShortStub; }

Complex through(const Part& part, Complex load, double frequency, double share) {
    const double w = 2 * kPi * frequency;
    if (share <= 0) return load;
    // What a line of this length turns a load into. The share of a line is its length, that of a part its effect.
    const auto line = [&](Complex end) {
        const Complex turn{part.loss * part.value * share / 1000 * std::log(10.0) / 20, w * part.delay * 1e-12 * part.value * share};
        // By the reflection, which only turns and shrinks: the tangent of a quarter of a wave has no end.
        return impedanceOf(gammaOf(end, part.ohms) * std::exp(-2.0 * turn), part.ohms);
    };
    const auto shunt = [&](Complex admittance) { return std::abs(admittance) < 1e-300 ? load : beside(load, 1.0 / (admittance * share)); };
    switch (part.kind) {
        case Part::Kind::SeriesR: return load + part.value * share;
        case Part::Kind::SeriesL: return load + kJ * w * part.value * share;
        case Part::Kind::SeriesC: return part.value > 0 && w > 0 ? load - kJ / (w * part.value) * share : Complex{kHuge, 0};
        case Part::Kind::ShuntR: return part.value > 0 ? shunt(1.0 / part.value) : Complex{0, 0};
        case Part::Kind::ShuntL: return part.value > 0 && w > 0 ? shunt(-kJ / (w * part.value)) : Complex{0, 0};
        case Part::Kind::ShuntC: return shunt(kJ * w * part.value);
        case Part::Kind::Line: return part.ohms > 0 ? line(load) : load;
        case Part::Kind::OpenStub: return part.ohms > 0 ? beside(load, line({kHuge, 0})) : load;
        case Part::Kind::ShortStub: return part.ohms > 0 ? beside(load, line({0, 0})) : load;
    }
    return load;
}

Complex through(const std::vector<Part>& parts, Complex load, double frequency) {
    for (const Part& part : parts) load = through(part, load, frequency);
    return load;
}

std::vector<Complex> way(const Part& part, Complex load, double frequency, double reference, int steps) {
    std::vector<Complex> points;
    for (int i = 0; i <= steps; ++i) points.push_back(gammaOf(through(part, load, frequency, static_cast<double>(i) / steps), reference));
    return points;
}

std::vector<std::vector<Part>> matches(Complex load, double source, double frequency) {
    std::vector<std::vector<Part>> found;
    const double r = load.real(), x = load.imag(), w = 2 * kPi * frequency;
    if (r <= 0 || source <= 0 || w <= 0 || std::abs(load) >= kHuge) return found;
    const auto add = [&](bool shuntFirst, double reactance, double susceptance) {
        std::vector<Part> parts;
        const auto series = [&] {
            if (std::abs(reactance) < 1e-9 * source) return;
            Part part;
            if (reactance > 0) part.kind = Part::Kind::SeriesL, part.value = reactance / w;
            else part.kind = Part::Kind::SeriesC, part.value = -1 / (w * reactance);
            parts.push_back(part);
        };
        const auto shunt = [&] {
            if (std::abs(susceptance) < 1e-9 / source) return;
            Part part;
            if (susceptance > 0) part.kind = Part::Kind::ShuntC, part.value = susceptance / w;
            else part.kind = Part::Kind::ShuntL, part.value = -1 / (w * susceptance);
            parts.push_back(part);
        };
        if (shuntFirst) shunt(), series(); else series(), shunt();
        if (std::find(found.begin(), found.end(), parts) == found.end()) found.push_back(parts);
    };
    // Across the load first, then in series: the admittance is brought to where its impedance has the resistance of the source.
    const double size = r * r + x * x, room = size - source * r;
    if (room >= 0) {
        for (const double sign : {1.0, -1.0}) {
            const double b = (x + sign * std::sqrt(r / source) * std::sqrt(room)) / size;
            const Complex there = 1.0 / (1.0 / load + kJ * b);
            add(true, -there.imag(), b);
        }
    }
    // In series first, then across.
    if (r <= source) {
        for (const double sign : {1.0, -1.0}) {
            const double whole = sign * std::sqrt(r * (source - r));
            const Complex there = 1.0 / Complex{r, whole};
            add(false, whole - x, -there.imag());
        }
    }
    return found;
}

Complex Parameters::between(double frequency, int to, int from) const {
    if (frequencies.empty()) return {};
    const auto after = std::lower_bound(frequencies.begin(), frequencies.end(), frequency);
    if (after == frequencies.begin()) return at(0, to, from);
    if (after == frequencies.end()) return at(frequencies.size() - 1, to, from);
    const std::size_t i = static_cast<std::size_t>(after - frequencies.begin());
    const double share = (frequency - frequencies[i - 1]) / (frequencies[i] - frequencies[i - 1]);
    return at(i - 1, to, from) * (1 - share) + at(i, to, from) * share;
}

int portsOfName(const std::string& fileName) {
    const std::size_t dot = fileName.rfind('.');
    if (dot == std::string::npos) return 0;
    std::string ending = fileName.substr(dot + 1);
    for (char& c : ending) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ending.size() < 3 || ending.size() > 5 || ending.front() != 's' || ending.back() != 'p') return 0;
    int ports = 0;
    for (std::size_t i = 1; i + 1 < ending.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(ending[i]))) return 0;
        ports = ports * 10 + (ending[i] - '0');
    }
    return ports;
}

Parameters readTouchstone(const std::string& text, int ports) {
    if (ports < 0 || ports > 99) throw std::runtime_error("This file has too many ports");
    Parameters read;
    double unit = 1e9;
    char form = 'M', kind = 'S';   // MA, DB or RI; S, Y or Z
    bool options = false, twoFirst = true;
    // The numbers of all lines in one row; where each line began tells one port from two when the name does not.
    std::vector<double> numbers;
    std::vector<std::size_t> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (const std::size_t remark = line.find('!'); remark != std::string::npos) line.resize(remark);
        for (char& c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::istringstream words(line);
        std::string word;
        if (!(words >> word)) continue;
        if (word[0] == '[') {
            // Version 2: a few keywords matter, the numbers follow [Network Data] as before.
            if (line.find("[NUMBER OF PORTS]") != std::string::npos) ports = std::atoi(line.substr(line.find(']') + 1).c_str());
            if (line.find("[TWO-PORT DATA ORDER]") != std::string::npos) twoFirst = line.find("21_12") != std::string::npos;
            if (line.find("[NOISE DATA]") != std::string::npos || line.find("[END]") != std::string::npos) break;
            if (line.find("[MATRIX FORMAT]") != std::string::npos && line.find("FULL") == std::string::npos) throw std::runtime_error("Only whole matrices are read from Touchstone files");
            continue;
        }
        if (word[0] == '#') {
            if (options) continue;   // only the first counts
            options = true;
            if (word.size() > 1) words = std::istringstream(line.substr(line.find('#') + 1));
            while (words >> word) {
                if (word == "HZ") unit = 1;
                else if (word == "KHZ") unit = 1e3;
                else if (word == "MHZ") unit = 1e6;
                else if (word == "GHZ") unit = 1e9;
                else if (word == "S" || word == "Y" || word == "Z") kind = word[0];
                else if (word == "G" || word == "H") throw std::runtime_error("Touchstone files with G or H parameters are not read");
                else if (word == "MA" || word == "DB" || word == "RI") form = word[0];
                else if (word == "R" && !(words >> read.reference)) throw std::runtime_error("The reference impedance of the file is no number");
            }
            continue;
        }
        lines.push_back(numbers.size());
        do {
            std::istringstream one(word);
            one.imbue(std::locale::classic());
            double value = 0;
            char rest = 0;
            if (!(one >> value) || one >> rest || !std::isfinite(value)) throw std::runtime_error("This is no Touchstone file: \"" + word + "\" is no number");
            numbers.push_back(value);
        } while (words >> word);
    }
    if (lines.empty()) throw std::runtime_error("There are no numbers in this file");
    if (read.reference <= 0) throw std::runtime_error("The reference impedance of the file is no number");
    if (ports == 0) {
        const std::size_t first = (lines.size() > 1 ? lines[1] : numbers.size()) - 1;
        ports = first == 2 ? 1 : first == 8 ? 2 : 0;
        if (ports == 0) throw std::runtime_error("How many ports the file has is told by its name: .s1p, .s2p ...");
    }
    if (ports < 1 || ports > 99) throw std::runtime_error("This file has too many ports");
    read.ports = ports;
    const std::size_t count = static_cast<std::size_t>(ports * ports), row = 1 + 2 * count;
    if (kind != 'S' && ports > 1) throw std::runtime_error("Y and Z parameters are read for one port only");
    for (std::size_t at = 0; at + row <= numbers.size(); at += row) {
        const double frequency = numbers[at] * unit;
        // After the numbers of a two-port may come those of its noise: the frequency goes back.
        if (!read.frequencies.empty() && frequency <= read.frequencies.back()) break;
        std::vector<Complex> values(count);
        for (std::size_t k = 0; k < count; ++k) {
            const double a = numbers[at + 1 + 2 * k], b = numbers[at + 2 + 2 * k];
            Complex value = form == 'R' ? Complex{a, b} : std::polar(form == 'D' ? std::pow(10.0, a / 20) : std::max(0.0, a), b * kPi / 180);
            if (form == 'M' && a < 0) value = -std::polar(-a, b * kPi / 180);
            // Two ports are written by columns: S11, S21, S12, S22.
            const std::size_t place = ports == 2 && twoFirst && (k == 1 || k == 2) ? 3 - k : k;
            values[place] = value;
        }
        if (kind != 'S') {
            // Version 1 divides them by the reference.
            const Complex z = kind == 'Z' ? values[0] : over({1, 0}, values[0]);
            values[0] = gammaOf(z * read.reference, read.reference);
        }
        read.frequencies.push_back(frequency);
        read.values.push_back(std::move(values));
    }
    if (read.frequencies.empty()) throw std::runtime_error("There are too few numbers in this file for its ports");
    return read;
}

}  // namespace ctrleda::core::smith
