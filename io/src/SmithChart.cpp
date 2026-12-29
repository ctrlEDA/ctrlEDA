#include "ctrleda/io/SmithChart.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>

#include "ctrleda/io/Outputs.h"

namespace ctrleda::io {

using core::smith::Complex;

const std::vector<SmithCircle>& smithGrid() {
    static const std::vector<SmithCircle> grid = [] {
        std::vector<SmithCircle> lines;
        for (const double r : {0.0, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0}) {
            const double radius = 1 / (1 + r);
            lines.push_back({1 - radius, 0, radius, r, false, 1 - 2 * radius, 0});
        }
        for (const double size : {0.2, 0.5, 1.0, 2.0, 5.0, 10.0}) {
            for (const double x : {size, -size}) {
                const Complex edge = (Complex(0, x) - 1.0) / (Complex(0, x) + 1.0);   // where the arc meets the circle of 1
                lines.push_back({1, 1 / x, 1 / size, x, true, edge.real(), edge.imag()});
            }
        }
        return lines;
    }();
    return grid;
}

namespace {
std::string number(double value, const char* format = "%.5g") {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, format, value == 0 ? 0.0 : value);
    return buffer;
}
std::string escaped(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}
std::string hertz(double f) {
    return f >= 1e9 ? number(f / 1e9) + " GHz" : f >= 1e6 ? number(f / 1e6) + " MHz" : f >= 1e3 ? number(f / 1e3) + " kHz" : number(f) + " Hz";
}
std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
}  // namespace

std::string smithSvg(const std::vector<SmithCurve>& curves, double reference, bool admittance, const std::string& title) {
    constexpr double size = 800, middle = 400, radius = 340;
    const auto x = [&](double at) { return number(middle + at * radius, "%.2f"); };
    const auto y = [&](double at) { return number(middle - at * radius, "%.2f"); };
    std::ostringstream out;
    const double legend = 24.0 * static_cast<double>(curves.size()) + 16;
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << size << "\" height=\"" << size + legend << "\" viewBox=\"0 0 " << size << " " << size + legend
        << "\" font-family=\"sans-serif\" font-size=\"13\">\n<rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/>\n<clipPath id=\"unit\"><circle cx=\"" << middle << "\" cy=\"" << middle
        << "\" r=\"" << radius << "\"/></clipPath>\n<g clip-path=\"url(#unit)\" fill=\"none\" stroke-width=\"1\">\n";
    for (int turn = admittance ? 1 : 0; turn >= 0; --turn) {   // the admittance: the same, turned by half
        const double side = turn ? -1 : 1;
        for (const SmithCircle& line : smithGrid()) {
            if (!line.reactance && line.value == 0) continue;
            out << "<circle cx=\"" << x(side * line.x) << "\" cy=\"" << y(side * line.y) << "\" r=\"" << number(line.radius * radius, "%.2f") << "\" stroke=\"" << (turn ? "#e6c9a8" : "#b8c4d0") << "\"/>\n";
        }
    }
    out << "<path d=\"M" << x(-1) << " " << y(0) << "H" << x(1) << "\" stroke=\"#8794a1\"/>\n</g>\n<circle cx=\"" << middle << "\" cy=\"" << middle << "\" r=\"" << radius
        << "\" fill=\"none\" stroke=\"#4a5560\" stroke-width=\"1.5\"/>\n<g fill=\"#4a5560\" font-size=\"11\">\n";
    for (const SmithCircle& line : smithGrid()) {
        if (line.reactance) {
            out << "<text x=\"" << x(line.labelX * 1.05) << "\" y=\"" << y(line.labelY * 1.05 - 0.012) << "\" text-anchor=\"middle\">" << (line.value < 0 ? "-j" : "j") << number(std::abs(line.value)) << "</text>\n";
        } else if (line.value > 0) {
            out << "<text x=\"" << x(line.labelX + 0.008) << "\" y=\"" << y(0.012) << "\">" << number(line.value) << "</text>\n";
        }
    }
    out << "</g>\n";
    static const char* const colours[] = {"#c0392b", "#1f6fb2", "#1e8449", "#8e44ad", "#b9770e", "#117a8b"};
    std::size_t index = 0;
    std::ostringstream names;
    for (const SmithCurve& curve : curves) {
        const std::string colour = curve.colour.empty() ? colours[index % 6] : escaped(curve.colour);
        std::ostringstream path;
        for (std::size_t i = 0; i < curve.gammas.size(); ++i) path << (i ? "L" : "M") << x(curve.gammas[i].real()) << " " << y(curve.gammas[i].imag());
        if (curve.gammas.size() > 1) out << "<path d=\"" << path.str() << "\" fill=\"none\" stroke=\"" << colour << "\" stroke-width=\"2\"/>\n";
        for (std::size_t i = 0; i < curve.gammas.size(); ++i) {
            if (!curve.dots && curve.gammas.size() > 1 && i + 1 != curve.gammas.size()) continue;
            out << "<circle cx=\"" << x(curve.gammas[i].real()) << "\" cy=\"" << y(curve.gammas[i].imag()) << "\" r=\"4\" fill=\"" << colour << "\"/>\n";
        }
        const double line = size + 24.0 * static_cast<double>(index);
        names << "<rect x=\"40\" y=\"" << line - 9 << "\" width=\"22\" height=\"4\" fill=\"" << colour << "\"/><text x=\"70\" y=\"" << line - 2 << "\">" << escaped(curve.name);
        if (!curve.frequencies.empty()) names << (curve.name.empty() ? "" : ", ") << hertz(curve.frequencies.front()) << (curve.frequencies.size() > 1 ? " - " + hertz(curve.frequencies.back()) : "");
        names << "</text>\n";
        ++index;
    }
    out << names.str() << "<text x=\"40\" y=\"30\" font-size=\"16\">" << escaped(title) << "</text>\n<text x=\"760\" y=\"30\" text-anchor=\"end\">Z0 = " << number(reference) << " \xCE\xA9</text>\n</svg>\n";
    return out.str();
}

std::vector<std::pair<std::string, core::smith::Parameters>> sourceImpedances(const core::Schematic& schematic, const SimResult& result, double reference) {
    std::vector<std::pair<std::string, core::smith::Parameters>> found;
    if (!result.complex || result.points() == 0 || reference <= 0) return found;
    // Where each source lies: its line in the netlist, "V1 plus minus ...".
    std::map<std::string, std::pair<std::string, std::string>> sources;
    std::map<std::string, std::string> shown;
    std::istringstream netlist(spiceNetlist(schematic, ""));
    for (std::string line; std::getline(netlist, line);) {
        if (line.empty() || (line[0] != 'V' && line[0] != 'v')) continue;
        std::istringstream words(line);
        std::string name, plus, minus;
        if (words >> name >> plus >> minus) sources[lower(name)] = {lower(plus), lower(minus)}, shown[lower(name)] = name;
    }
    const auto named = [&](const std::string& name) {
        for (std::size_t i = 1; i < result.names.size(); ++i) if (lower(result.names[i]) == name) return static_cast<int>(i);
        return -1;
    };
    const auto at = [&](int variable, std::size_t point) {
        const auto v = static_cast<std::size_t>(variable);
        return Complex(result.real[v][point], v < result.imag.size() && point < result.imag[v].size() ? result.imag[v][point] : 0);
    };
    for (const auto& [name, pins] : sources) {
        int current = named("i(" + name + ")");
        if (current < 0) current = named(name + "#branch");
        const int plus = pins.first == "0" ? 0 : named("v(" + pins.first + ")"), minus = pins.second == "0" ? 0 : named("v(" + pins.second + ")");
        if (current < 0 || plus < 0 || minus < 0) continue;
        core::smith::Parameters parameters;
        parameters.reference = reference;
        for (std::size_t point = 0; point < result.points(); ++point) {
            const Complex volts = (plus ? at(plus, point) : Complex{}) - (minus ? at(minus, point) : Complex{});
            const Complex amperes = -at(current, point);   // SPICE counts the current into the plus pin of the source
            parameters.frequencies.push_back(result.real[0][point]);
            // (V/I - Z0) / (V/I + Z0), also where no current flows
            const Complex whole = volts + amperes * reference;
            parameters.values.push_back({std::abs(whole) > 0 ? (volts - amperes * reference) / whole : Complex{1, 0}});
        }
        found.emplace_back(shown[name], std::move(parameters));
    }
    return found;
}

}  // namespace ctrleda::io
