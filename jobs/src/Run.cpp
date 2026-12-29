#include "ctrleda/jobs/Run.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include <nlohmann/json.hpp>

#include "ctrleda/core/Length.h"
#include "ctrleda/core/SchCheck.h"
#include "ctrleda/drc/Drc.h"
#include "ctrleda/io/BoardFile.h"
#include "ctrleda/io/Fabrication.h"
#include "ctrleda/io/Ipc2581.h"
#include "ctrleda/io/KicadImport.h"
#include "ctrleda/io/Odb.h"
#include "ctrleda/io/Outputs.h"
#include "ctrleda/io/Specctra.h"
#include "ctrleda/io/View3d.h"
#include "ctrleda/step/Step.h"

namespace ctrleda::jobs {

namespace fs = std::filesystem;
using namespace core;
using nlohmann::json;

namespace {

// The names of files are UTF-8 everywhere in the program; on Windows its manifest says so.
std::string text(const fs::path& path) { return path.generic_string(); }
fs::path utf8(const std::string& name) { return fs::path(name); }

std::string projectName(const Board& board, const Around& around) {
    std::string name = around.boardFile.empty() ? board.name : text(around.boardFile.stem());
    if (name.empty()) name = "board";
    for (char& c : name) if (c == '/' || c == '\\' || c == ':' || c == ' ') c = '_';
    return name;
}

fs::path folderOf(const Around& around) {
    std::error_code error;
    const fs::path at = around.boardFile.empty() ? fs::current_path(error) : fs::absolute(around.boardFile, error).parent_path();
    return at.lexically_normal();
}

// A folder of its own for what goes through files; gone at the end.
class Scratch {
public:
    Scratch() {
        std::random_device random;
        m_path = fs::temp_directory_path() / ("ctrleda-jobs-" + std::to_string(random()) + std::to_string(random()));
        fs::create_directories(m_path);
    }
    ~Scratch() { std::error_code error; fs::remove_all(m_path, error); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    const fs::path& path() const { return m_path; }
private:
    fs::path m_path;
};

// A name inside the output: no full path and no way out of it.
std::string inside(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    const fs::path path = fs::path(utf8(name)).lexically_normal();
    const std::string plain = text(path);
    if (plain.empty() || plain == "." || path.is_absolute() || path.has_root_name() || path.has_root_directory() || plain.substr(0, 2) == "..") throw std::runtime_error("'" + name + "' leads out of the folder of the output");
    return plain;
}

std::string readable(double mm) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%.3f", mm);
    return buffer;
}

std::string findings(const Board& board, const Job& job, bool schematic, int& told) {
    struct Finding { std::string type, message, sheet; bool error; Point at; };
    std::vector<Finding> list;
    const std::string show = jobOption(job, "show");
    const auto add = [&](Finding one) { if (show == "all" || (show == "errors") == one.error) list.push_back(std::move(one)); };
    if (schematic) {
        for (const SchProblem& p : checkSchematicOf(board)) add({p.type, p.message, p.sheet, !p.warning, p.at});
    } else {
        for (const drc::Violation& v : drc::check(board).violations) add({v.type, v.message, v.layer >= 0 ? board.layerName(v.layer) : std::string(), v.severity == Severity::Error, v.at});
    }
    told = static_cast<int>(list.size());
    if (jobOption(job, "format") == "json") {
        json j = {{"board", board.name}, {"check", schematic ? "schematic" : "board"}, {"findings", json::array()}};
        for (const Finding& one : list) {
            json entry = {{"type", one.type}, {"severity", one.error ? "error" : "warning"}, {"message", one.message}, {"at_mm", {toMm(one.at.x), toMm(one.at.y)}}};
            if (!one.sheet.empty()) entry[schematic ? "sheet" : "layer"] = one.sheet;
            j["findings"].push_back(entry);
        }
        return j.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    }
    std::ostringstream out;
    out << (schematic ? "Check of the schematic of " : "Check of the board ") << board.name << "\n" << list.size() << " findings\n\n";
    for (const Finding& one : list) {
        out << (one.error ? "error    " : "warning  ") << one.type << "  " << one.message;
        if (!one.sheet.empty()) out << "  [" << one.sheet << "]";
        out << "  at " << readable(toMm(one.at.x)) << ", " << readable(toMm(one.at.y)) << " mm\n";
    }
    return out.str();
}

std::string picture(const Board& board, const Job& job) {
    const auto size = [&](const char* key) { return std::clamp(std::atoi(jobOption(job, key).c_str()), 64, 8000); };
    const std::string side = jobOption(job, "side");
    io::SceneOptions options;
    options.style = io::drawingStyle();
    const io::Scene scene = io::buildScene(board, options);
    const io::Camera camera = io::fitCamera(scene, size("width"), size("height"), side == "slant" ? -30 : 0, side == "slant" ? 50 : side == "front" ? 90 : -90);
    return io::encodePng(io::render(scene, camera, io::colourOf(options.style.canvas)));
}

// The files of a folder, by their names in it.
void readFolder(const fs::path& folder, const std::string& into, Files& files) {
    for (const auto& entry : fs::recursive_directory_iterator(folder)) {
        if (entry.is_regular_file()) files[into + text(entry.path().lexically_relative(folder))] = io::readTextFile(text(entry.path()));
    }
}

bool within(const fs::path& path, const fs::path& folder) {
    std::error_code error;
    const std::string way = text(fs::weakly_canonical(path, error).lexically_relative(fs::weakly_canonical(folder, error)));
    return !error && !way.empty() && way.substr(0, 2) != "..";
}

// Runs a command in the folder of the board. Returns what it ended with.
int command(const std::string& line, const fs::path& folder, const fs::path& output, std::string& wrote) {
#ifdef _WIN32
    const std::string whole = "cd /d \"" + text(folder) + "\" && (" + line + ") 2>&1";
    _putenv_s("CTRLEDA_OUTPUT", text(output).c_str());   // before the line is read: cmd fills %CTRLEDA_OUTPUT% in then
    FILE* pipe = _popen(whole.c_str(), "rb");
#else
    const auto quoted = [](const std::string& word) {
        std::string made = "'";
        for (char c : word) made += c == '\'' ? std::string("'\\''") : std::string(1, c);
        return made + "'";
    };
    const std::string whole = "cd " + quoted(text(folder)) + " && export CTRLEDA_OUTPUT=" + quoted(text(output)) + " && {\n" + line + "\n} 2>&1";
    FILE* pipe = popen(whole.c_str(), "r");
#endif
    if (!pipe) throw std::runtime_error("the command cannot be started");
    char buffer[4096];
    for (std::size_t got = 0; (got = fread(buffer, 1, sizeof buffer, pipe)) > 0;) wrote.append(buffer, got);
#ifdef _WIN32
    return _pclose(pipe);
#else
    const int end = pclose(pipe);
    return WIFEXITED(end) ? WEXITSTATUS(end) : 1;
#endif
}

}  // namespace

std::string filled(const std::string& given, const Board& board, const Around& around, const std::string& variant) {
    std::string result;
    for (std::size_t i = 0; i < given.size(); ++i) {
        const std::size_t end = given.compare(i, 2, "${") == 0 ? given.find('}', i) : std::string::npos;
        if (end == std::string::npos) {
            result += given[i];
            continue;
        }
        const std::string name = given.substr(i + 2, end - i - 2);
        const SheetInfo& sheet = board.schematic.sheet;
        std::string value;
        bool known = true;
        if (name == "PROJECTNAME" || name == "BOARD") value = projectName(board, around);
        else if (name == "KIPRJMOD" || name == "FOLDER") value = text(folderOf(around));
        else if (name == "TITLE") value = sheet.title;
        else if (name == "REVISION" || name == "REV") value = sheet.revision;
        else if (name == "COMPANY") value = sheet.company;
        else if (name == "ISSUE_DATE") value = sheet.date;
        else if (name == "VARIANT") value = variant;
        else if (name == "DATE" || name == "CURRENT_DATE") {
            const std::time_t now = std::time(nullptr);
            char day[16];
            std::strftime(day, sizeof day, "%Y-%m-%d", std::localtime(&now));
            value = day;
        } else if (const char* set = std::getenv(name.c_str())) value = set;
        else known = false;
        result += known ? value : given.substr(i, end - i + 1);
        i = end;
    }
    return result;
}

std::string statistics(const Board& board, bool asJson) {
    const auto area = [](const std::vector<Point>& ring) {
        double twice = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Point a = ring[i], b = ring[(i + 1) % ring.size()];
            twice += toMm(a.x) * toMm(b.y) - toMm(b.x) * toMm(a.y);
        }
        return std::abs(twice) / 2;
    };
    double left = 0, right = 0, low = 0, high = 0, whole = area(board.outline);
    for (std::size_t i = 0; i < board.outline.size(); ++i) {
        const double x = toMm(board.outline[i].x), y = toMm(board.outline[i].y);
        left = i ? std::min(left, x) : x, right = i ? std::max(right, x) : x, low = i ? std::min(low, y) : y, high = i ? std::max(high, y) : y;
    }
    for (const auto& ring : board.cutouts) whole -= area(ring);
    int front = 0, back = 0, notPlaced = 0, pads = 0, padsThrough = 0;
    std::map<std::pair<double, bool>, int> holes;   // size, of vias
    for (const Footprint& part : board.footprints) {
        ++(part.side == Side::Back ? back : front);
        if (part.doNotPlace) ++notPlaced;
        for (const Pad& pad : part.pads) {
            ++pads;
            if (pad.drill > 0) ++padsThrough, ++holes[{toMm(pad.drill), false}];
        }
    }
    for (const Via& via : board.vias) ++holes[{toMm(via.drill), true}];
    std::vector<double> lengths(static_cast<std::size_t>(std::max(1, board.copperLayers)), 0.0);
    for (const Track& track : board.tracks) if (track.layer >= 0 && track.layer < board.copperLayers) lengths[static_cast<std::size_t>(track.layer)] += trackLength(track) / 1e6;
    Coord thinnest = 0;
    for (const Track& track : board.tracks) thinnest = thinnest ? std::min(thinnest, track.width) : track.width;
    const int unconnected = drc::check(board).unconnected;
    if (asJson) {
        json j = {{"name", board.name}, {"width_mm", right - left}, {"height_mm", high - low}, {"area_mm2", whole}, {"thickness_mm", toMm(board.thickness)}, {"copper_layers", board.copperLayers},
                  {"parts", {{"front", front}, {"back", back}, {"not_placed", notPlaced}}}, {"pads", pads}, {"pads_with_hole", padsThrough}, {"vias", board.vias.size()},
                  {"tracks", board.tracks.size()}, {"thinnest_track_mm", toMm(thinnest)}, {"pours", board.zones.size()}, {"nets", board.nets.empty() ? 0 : board.nets.size() - 1}, {"not_connected", unconnected}, {"holes", json::array()}, {"track_length_mm", json::object()}};
        for (const auto& [hole, count] : holes) j["holes"].push_back({{"diameter_mm", hole.first}, {"count", count}, {"of", hole.second ? "vias" : "pads"}});
        for (std::size_t i = 0; i < lengths.size(); ++i) j["track_length_mm"][board.layerName(static_cast<int>(i))] = lengths[i];
        return j.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    }
    std::ostringstream out;
    out << "Board " << board.name << "\n\n"
        << "Size            " << readable(right - left) << " x " << readable(high - low) << " mm, " << readable(whole / 100) << " cm2\n"
        << "Thickness       " << readable(toMm(board.thickness)) << " mm, " << board.copperLayers << " layers of copper\n"
        << "Parts           " << front + back << " (front " << front << ", back " << back << ", not placed " << notPlaced << ")\n"
        << "Pads            " << pads << " (" << padsThrough << " with a hole)\n"
        << "Vias            " << board.vias.size() << "\n"
        << "Nets            " << (board.nets.empty() ? 0 : board.nets.size() - 1) << ", " << unconnected << " connections missing\n"
        << "Tracks          " << board.tracks.size();
    if (thinnest) out << ", the thinnest " << readable(toMm(thinnest)) << " mm";
    out << "\nPours           " << board.zones.size() << "\n\nLength of tracks\n";
    for (std::size_t i = 0; i < lengths.size(); ++i) out << "  " << board.layerName(static_cast<int>(i)) << "  " << readable(lengths[i]) << " mm\n";
    out << "\nHoles\n";
    for (const auto& [hole, count] : holes) out << "  " << readable(hole.first) << " mm  " << count << (hole.second ? "  vias\n" : "  pads\n");
    return out.str();
}

JobResult runJob(const Board& given, const Job& job, const Around& around, Files& files) {
    JobResult result;
    result.id = job.id, result.ran = true;
    const JobKind* kind = jobKind(job.kind);
    if (!kind) {
        result.message = "this program does not do " + job.kind;
        return result;
    }
    const std::string variant = jobOption(job, "variant"), name = projectName(given, around), tag = variant.empty() ? std::string() : "-" + variant;
    const auto put = [&](std::string file, std::string content) {
        file = inside(file);
        result.files.push_back(file);
        files[file] = std::move(content);
    };
    const auto fill = [&](const std::string& key) { return filled(jobOption(job, key), given, around, variant); };
    // The file the job names, a folder ("lists/") before the usual name, or the usual name; the ending is added to a name without one.
    const auto one = [&](const std::string& usual, std::string content) {
        std::string file = fill("file");
        if (file.empty() || file.back() == '/') file += usual;
        else if (!fs::path(utf8(file)).has_extension()) file += text(fs::path(utf8(usual)).extension());
        put(file, std::move(content));
    };
    const auto many = [&](Files made) {
        std::string folder = fill("folder");
        if (!folder.empty() && folder.back() != '/') folder += '/';
        for (auto& [file, content] : made) put(folder + file, std::move(content));
    };
    try {
        if (!variant.empty() && given.findVariant(variant) < 0) throw std::runtime_error("the board has no variant " + variant);
        const Board built = variant.empty() ? Board() : given.withVariant(variant);
        const Board& board = variant.empty() ? given : built;
        const std::string what = job.kind, format = jobOption(job, "format");
        result.good = true;
        if (kind->painted) {
            std::string content, problem;
            if (!around.paint) throw std::runtime_error("only the program with its window draws this: ctrlEDA --jobs <board>");
            if (!around.paint(board, job, content, problem)) throw std::runtime_error(problem.empty() ? "it could not be drawn" : problem);
            one(name + tag + (what == "schematic_pdf" ? "-schematic.pdf" : "-board.pdf"), std::move(content));
        } else if (what == "check_board" || what == "check_schematic") {
            int told = 0;
            std::string report = findings(board, job, what == "check_schematic", told);
            one(name + (what == "check_board" ? "-board-check" : "-schematic-check") + (format == "json" ? ".json" : ".txt"), std::move(report));
            if (told) result.message = std::to_string(told) + " findings";
            result.good = !told || !jobSwitch(job, "fail");
        } else if (what == "fabrication") {
            Files made = io::fabricationFiles(board, name);
            made[name + "-bom.csv"] = io::bomCsv(board);
            for (auto& [file, content] : io::assemblyExtras(board, name)) made[file] = std::move(content);
            if (std::string marks = io::fiducialsCsv(board); !marks.empty()) made[name + "-fiducials.csv"] = std::move(marks);
            made[name + "-placement.csv"] = io::placementCsv(board);
            made[name + "-top.pos"] = io::placementPos(board, Side::Front), made[name + "-bottom.pos"] = io::placementPos(board, Side::Back);
            made[name + ".ipc"] = io::ipcD356(board);
            many(std::move(made));
        } else if (what == "gerbers" || what == "drill") {
            std::set<std::string> layers;   // as the files have them: F_Cu
            std::istringstream words(jobOption(job, "layers"));
            for (std::string word; std::getline(words, word, ',');) {
                word.erase(std::remove(word.begin(), word.end(), ' '), word.end());
                if (word == "F.Silkscreen" || word == "B.Silkscreen") word = word.substr(0, 1) + ".SilkS";
                std::replace(word.begin(), word.end(), '.', '_');
                if (!word.empty()) layers.insert(word);
            }
            Files made;
            for (auto& [file, content] : io::fabricationFiles(board, name)) {
                const std::string ending = text(fs::path(utf8(file)).extension()), layer = file.size() > name.size() + 5 ? file.substr(name.size() + 1, file.size() - name.size() - 5) : std::string();
                if (what == "gerbers" ? ending == ".gbr" && (layers.empty() || layers.count(layer)) : ending == ".drl" || file == name + "-via-notes.txt") made[file] = std::move(content);
            }
            if (made.empty()) throw std::runtime_error(what == "drill" ? "the board has no holes" : "the board has none of these layers");
            many(std::move(made));
        } else if (what == "placement") {
            const std::string side = jobOption(job, "side");
            if (format == "openpnp") {
                std::string file = fill("file");
                for (const Side each : {Side::Front, Side::Back}) {
                    if ((each == Side::Front ? "back" : "front") == side) continue;
                    // Two sides are two files.
                    std::string mine = file.empty() || file.back() == '/' ? file + name + tag + (each == Side::Front ? "-top.pos" : "-bottom.pos") : file;
                    if (!file.empty() && file.back() != '/' && side == "both") {
                        const fs::path path(utf8(file));
                        mine = text(path.parent_path() / utf8(text(path.stem()) + (each == Side::Front ? "-top" : "-bottom") + (path.has_extension() ? text(path.extension()) : ".pos")));
                    }
                    put(mine, io::placementPos(board, each));
                }
            } else {
                Board shown = board;
                if (side != "both") for (Footprint& part : shown.footprints) if ((part.side == Side::Front) != (side == "front")) part.doNotPlace = true;
                one(name + tag + "-placement" + (format == "csv" ? "" : "-" + format) + ".csv", format == "csv" ? io::placementCsv(shown) : io::placementCsv(shown, format));
            }
        } else if (what == "bom") {
            const std::string csv = format == "jlcpcb" || format == "pcbway" ? io::bomCsv(board, format) : io::bomCsv(board);
            if (format == "xlsx") one(name + tag + "-bom.xlsx", io::xlsxFromCsv(csv));
            else one(name + tag + "-bom" + (format == "csv" ? "" : "-" + format) + ".csv", csv);
        } else if (what == "ipc2581") {
            one(name + "-ipc2581.xml", io::ipc2581(board, name));
        } else if (what == "odb") {
            one(name + "-odb.zip", io::odbArchive(board, name));
        } else if (what == "ipcd356") {
            one(name + ".ipc", io::ipcD356(board));
        } else if (what == "stackup") {
            one(name + "-stackup.txt", io::stackupText(board, name));
        } else if (what == "statistics") {
            one(name + "-statistics" + (format == "json" ? ".json" : ".txt"), statistics(board, format == "json"));
        } else if (what == "step") {
            const Scratch scratch;
            const std::string file = text(scratch.path() / "board.step");
            step::writeBoardStep(board, file, jobSwitch(job, "parts"));
            one(name + tag + ".step", io::readTextFile(file));
        } else if (what == "dxf") {
            one(name + ".dxf", io::boardDxf(board));
        } else if (what == "dsn") {
            one(name + ".dsn", io::specctraDsn(board));
        } else if (what == "netlist") {
            if (board.schematic.empty()) throw std::runtime_error("the board has no schematic");
            if (format == "spice") one(name + ".cir", io::spiceNetlist(board.schematic, board.name));
            else one(name + ".net", io::writeKicadNetlist(io::schematicNetlist(board.schematic), name));
        } else if (what == "schematic_svg") {
            if (board.schematic.empty()) throw std::runtime_error("the board has no schematic");
            // A file for each sheet.
            const std::vector<std::vector<int>> paths = sheetPaths(board.schematic);
            const auto globals = globalNameSheets(board.schematic);
            std::string file = fill("file");
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const Schematic* sheet = board.schematic.sheetAt(paths[i]);
                if (!sheet) continue;
                const std::string number = paths.size() > 1 ? "-" + std::to_string(i + 1) : std::string();
                std::string mine = file.empty() || file.back() == '/' ? file + name + tag + "-schematic" + number + ".svg" : file;
                if (!file.empty() && file.back() != '/') {
                    const fs::path path(utf8(file));
                    mine = text(path.parent_path() / utf8(text(path.stem()) + number + (path.has_extension() ? text(path.extension()) : ".svg")));
                }
                put(mine, io::renderSchematicSvg(*sheet, io::drawingStyle(), board.name, static_cast<int>(i) + 1, static_cast<int>(paths.size()), &globals));
            }
        } else if (what == "board_svg") {
            io::SvgOptions options;
            options.airwires = false;
            one(name + "-board.svg", io::renderSvg(board, options));
        } else if (what == "picture") {
            one(name + tag + "-3d.png", picture(board, job));
        } else if (what == "project") {
            Files made{{name + ".ctrlboard", io::writeBoard(given)}};
            if (jobSwitch(job, "beside") && !around.boardFile.empty()) {
                // The files beside it, not what lies in folders: outputs would be packed into themselves.
                for (const auto& entry : fs::directory_iterator(folderOf(around))) {
                    const std::string file = text(entry.path().filename());
                    if (entry.is_regular_file() && file[0] != '.' && entry.path().extension() != ".zip" && file != name + ".ctrlboard" && entry.file_size() < 200'000'000) made[file] = io::readTextFile(text(entry.path()));
                }
            }
            one(name + ".zip", io::zipArchive(made));
        } else if (what == "copy") {
            const std::string from = fill("from");
            if (from.empty()) throw std::runtime_error("the job does not say what to copy");
            const fs::path source = (folderOf(around) / utf8(from)).lexically_normal();
            if (!around.commands && !within(source, folderOf(around))) throw std::runtime_error("files outside the folder of the board are copied only when commands are allowed");
            std::string to = fill("to");
            if (!to.empty() && to.back() != '/') to += '/';
            Files made;
            if (fs::is_directory(source)) readFolder(source, {}, made);
            else if (fs::is_regular_file(source)) made[text(source.filename())] = io::readTextFile(text(source));
            for (auto& [file, content] : made) put(to + file, std::move(content));
            if (made.empty()) {
                result.message = "there is nothing to copy at " + from;
                result.good = !jobSwitch(job, "needed");
            }
        } else if (what == "command") {
            const std::string line = fill("command");
            if (line.empty()) throw std::runtime_error("the job has no command");
            if (!around.commands) throw std::runtime_error("commands are not allowed here: " + line);
            // It sees what the jobs before it wrote, and may change it and add to it.
            const Scratch scratch;
            for (const auto& [file, content] : files) {
                fs::create_directories((scratch.path() / utf8(file)).parent_path());
                io::writeTextFile(text(scratch.path() / utf8(file)), content);
            }
            std::string wrote;
            const int end = command(line, folderOf(around), scratch.path(), wrote);
            Files after;
            readFolder(scratch.path(), {}, after);
            for (const auto& [file, content] : after) if (const auto was = files.find(file); was == files.end() || was->second != content) result.files.push_back(file);
            files = std::move(after);
            if (jobSwitch(job, "keep") && !wrote.empty()) one(name + "-command-" + job.id + ".log", wrote);
            if (end != 0) result.message = "the command ended with " + std::to_string(end), result.good = jobSwitch(job, "any_end");
        } else {
            throw std::runtime_error("this program does not do " + what);
        }
    } catch (const std::exception& error) {
        result.good = false, result.files.clear();
        result.message = error.what();
        result.ran = false;
    }
    return result;
}

OutputResult run(const Board& board, const JobSet& set, const JobOutput& output, const Around& around) {
    OutputResult result;
    if (output.path.empty()) {
        result.message = "the output does not say where to";
        return result;
    }
    const std::vector<const Job*> jobs = jobsOf(set, output);
    Files files;
    bool good = true, write = true;
    int number = 0;
    for (const Job* job : jobs) {
        if (around.begins) around.begins(*job, ++number, static_cast<int>(jobs.size()));
        JobResult one = runJob(board, *job, around, files);
        good = good && one.good;
        write = write && one.ran;   // a check that found something did its work
        const bool stop = !one.good && around.stopAtFailure;
        result.jobs.push_back(std::move(one));
        if (stop) break;
    }
    const std::string path = filled(output.path, board, around);
    try {
        fs::path to = (folderOf(around) / utf8(path)).lexically_normal();
        if (output.archive && !to.has_extension()) to += ".zip";
        result.where = text(to);
        if (!write) {
            result.message = "nothing was written, a job could not do its work";
            return result;
        }
        if (files.empty()) {
            result.message = "the jobs wrote nothing";
            return result;
        }
        if (output.archive) {
            fs::create_directories(to.parent_path());
            io::writeTextFile(text(to), io::zipArchive(files));
        } else {
            for (const auto& [file, content] : files) {
                fs::create_directories((to / utf8(file)).parent_path());
                io::writeTextFile(text(to / utf8(file)), content);
            }
        }
        result.written = true, result.good = good;
    } catch (const std::exception& error) {
        result.message = error.what();
    }
    return result;
}

}  // namespace ctrleda::jobs
