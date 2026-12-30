#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "ctrleda/core/Surfaces.h"
#include "ctrleda/step/Step.h"
#include "helpers.h"

using namespace ctrleda;
using namespace ctrleda::core;

namespace {

void triangle(Mesh3& mesh, Vec3 a, Vec3 b, Vec3 c) {
    for (const Vec3 p : {a, b, c}) {
        mesh.vertices.push_back(static_cast<float>(p.x));
        mesh.vertices.push_back(static_cast<float>(p.y));
        mesh.vertices.push_back(static_cast<float>(p.z));
    }
}

// A profile (radius, height) turned about Z in `strips`, outside out when it runs upwards on its outer side.
void turned(Mesh3& mesh, const std::vector<std::pair<double, double>>& profile, int strips) {
    const auto at = [&](std::size_t i, int k) {
        const double angle = 2 * 3.14159265358979 * (k % strips) / strips;
        return Vec3{profile[i].first * std::cos(angle), profile[i].first * std::sin(angle), profile[i].second};
    };
    for (std::size_t i = 0; i + 1 < profile.size(); ++i) {
        for (int k = 0; k < strips; ++k) {
            if (profile[i].first > 0) triangle(mesh, at(i, k), at(i, k + 1), at(i + 1, k + 1));
            if (profile[i + 1].first > 0) triangle(mesh, at(i, k), at(i + 1, k + 1), at(i + 1, k));
        }
    }
}

void box(Mesh3& mesh, double size, bool inside) {
    const auto corner = [&](int i) { return Vec3{(i & 1 ? size : -size) / 2, (i & 2 ? size : -size) / 2, (i & 4 ? size : -size) / 2}; };
    for (const std::array<int, 4>& f : {std::array{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}}) {
        const std::array<int, 4> g = inside ? std::array{f[3], f[2], f[1], f[0]} : f;
        triangle(mesh, corner(g[0]), corner(g[1]), corner(g[2]));
        triangle(mesh, corner(g[0]), corner(g[2]), corner(g[3]));
    }
}

double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

double volumeOf(const Mesh3& mesh) {
    double room = 0;
    for (std::size_t t = 0; t < mesh.triangles(); ++t) {
        const float* v = &mesh.vertices[t * 9];
        room += (v[0] * (double(v[4]) * v[8] - double(v[5]) * v[7]) - v[1] * (double(v[3]) * v[8] - double(v[5]) * v[6]) + v[2] * (double(v[3]) * v[7] - double(v[4]) * v[6])) / 6;
    }
    return room;
}

int count(const SolidModel& model, Surface3::Kind kind) {
    int n = 0;
    for (const Body3& body : model.bodies) {
        for (const Face3& face : body.faces) n += face.surface.kind == kind;
    }
    return n;
}

// As a library keeps it: corners in steps of 1/65535 of the size.
std::shared_ptr<const Mesh3> stepped(const Mesh3& mesh) {
    Mesh3 made = mesh;
    for (std::size_t i = 0; i < made.vertices.size(); ++i) {
        const float low = mesh.min[i % 3], size = mesh.max[i % 3] - low;
        if (size > 0) made.vertices[i] = low + std::round((made.vertices[i] - low) / size * 65535.0f) / 65535.0f * size;
    }
    return finishMesh(std::move(made));
}

// A pin of radius 1 with a collar of radius 2 (rounded by 0.5 above), a chamfered foot and a round head.
Mesh3 pin() {
    std::vector<std::pair<double, double>> profile{{0, 0}, {0.6, 0}, {1, 0.4}, {1, 3}, {2, 3}, {2, 4}};
    for (int i = 1; i <= 8; ++i) profile.push_back({1.5 + 0.5 * std::cos(i * 3.14159265358979 / 16), 4 + 0.5 * std::sin(i * 3.14159265358979 / 16)});
    profile.push_back({1, 4.5});
    profile.push_back({1, 6});
    for (int i = 1; i <= 8; ++i) profile.push_back({i == 8 ? 0 : std::cos(i * 3.14159265358979 / 16), 6 + std::sin(i * 3.14159265358979 / 16)});
    Mesh3 mesh;
    turned(mesh, profile, 32);
    return mesh;
}

}  // namespace

TEST_CASE("The surfaces a turned pin was made of are found in its triangles") {
    const auto fresh = finishMesh(pin());
    for (const auto& mesh : {fresh, stepped(*fresh)}) {
        const SolidModel model = findSurfaces(*mesh);
        REQUIRE(model.bodies.size() == 1);
        CHECK(model.bodies[0].closed);
        CHECK(model.bodies[0].faces.size() == 9);
        CHECK(count(model, Surface3::Kind::Plane) == 3);
        CHECK(count(model, Surface3::Kind::Cylinder) == 3);
        CHECK(count(model, Surface3::Kind::Cone) == 1);
        CHECK(count(model, Surface3::Kind::Torus) == 1);
        CHECK(count(model, Surface3::Kind::Sphere) == 1);
        std::vector<double> radii;
        for (const Face3& face : model.bodies[0].faces) {
            CHECK(face.outward);
            if (face.surface.kind == Surface3::Kind::Cylinder) radii.push_back(face.surface.radius);
            if (face.surface.kind == Surface3::Kind::Torus) {
                CHECK(face.surface.radius == Catch::Approx(1.5).margin(0.001));
                CHECK(face.surface.second == Catch::Approx(0.5).margin(0.001));
            }
            if (face.surface.kind == Surface3::Kind::Sphere) CHECK(face.surface.origin.z == Catch::Approx(6).margin(0.001));
            if (face.surface.kind == Surface3::Kind::Cone) CHECK(face.surface.second == Catch::Approx(3.14159265 / 4).margin(0.002));
        }
        std::sort(radii.begin(), radii.end());
        REQUIRE(radii.size() == 3);
        CHECK(radii[0] == Catch::Approx(1).margin(0.0005));
        CHECK(radii[2] == Catch::Approx(2).margin(0.0005));
    }
}

TEST_CASE("A hole is a cylinder that faces inwards, a prism of six sides stays one") {
    Mesh3 ring;
    turned(ring, {{1, 0}, {3, 0}, {3, 2}, {1, 2}, {1, 0}}, 24);
    const SolidModel washer = findSurfaces(*finishMesh(std::move(ring)));
    REQUIRE(washer.bodies.size() == 1);
    CHECK(washer.bodies[0].closed);
    REQUIRE(washer.bodies[0].faces.size() == 4);
    for (const Face3& face : washer.bodies[0].faces) {
        if (face.surface.kind != Surface3::Kind::Cylinder) {
            CHECK(face.loops.size() == 2);
            continue;
        }
        CHECK(face.outward == (face.surface.radius > 2));
    }
    Mesh3 nut;
    turned(nut, {{0, 0}, {3, 0}, {3, 2}, {0, 2}}, 6);
    const SolidModel sides = findSurfaces(*finishMesh(std::move(nut)));
    CHECK(count(sides, Surface3::Kind::Plane) == 8);
    CHECK(count(sides, Surface3::Kind::Cylinder) == 0);
}

TEST_CASE("The walls of a hollow belong to the body around it, a block inside a body stays a body") {
    for (const bool hollow : {true, false}) {
        Mesh3 mesh;
        box(mesh, 10, false);
        box(mesh, 4, hollow);
        const SolidModel model = findSurfaces(*finishMesh(std::move(mesh)));
        REQUIRE(model.bodies.size() == 2);
        CHECK(model.bodies[0].closed);
        CHECK(model.bodies[1].closed);
        CHECK(std::max(model.bodies[0].hollowOf, model.bodies[1].hollowOf) == (hollow ? 0 : -1));
    }
}

TEST_CASE("A model that is inside out all over is turned") {
    Mesh3 mesh;
    box(mesh, 10, true);
    box(mesh, 4, true);
    const SolidModel model = findSurfaces(*finishMesh(std::move(mesh)));
    REQUIRE(model.bodies.size() == 2);
    for (const Body3& body : model.bodies) {
        CHECK(body.closed);
        CHECK(body.hollowOf < 0);
        for (const Face3& face : body.faces) CHECK(dot(face.surface.axis, face.surface.origin) > 0);
    }
}

TEST_CASE("The board as STEP has components with round surfaces and solids", "[3d][step]") {
    if (!step::available()) {
        SUCCEED("This build has no Open CASCADE");
        return;
    }
    Board board;
    board.setRectangularOutline(fromMm(20), fromMm(20));
    Footprint part = test::chip("J1", 10, 10);
    part.model = stepped(*finishMesh(pin()));
    board.footprints = {part};
    const std::string path = (std::filesystem::temp_directory_path() / "ctrleda-round.step").string();
    CHECK(step::writeBoardStep(board, path, true).parts == 1);
    std::ifstream in(path);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();   // Windows does not remove an open file
    for (const char* named : {"CYLINDRICAL_SURFACE", "CONICAL_SURFACE", "SPHERICAL_SURFACE", "TOROIDAL_SURFACE"}) CHECK(text.find(named) != std::string::npos);
    CHECK(text.find("POLY_LOOP") == std::string::npos);
    // Read back, the pin fills the room its shape has: less than the triangles left out by a smoother reading.
    const auto back = step::readStep(path);
    const double room = volumeOf(*back);
    const double pi = 3.14159265358979;
    const double foot = pi * 0.4 / 3 * (0.36 + 0.6 + 1), shank = pi * 2.6, collar = pi * 4, neck = pi * 1.5, head = 2 * pi / 3;
    // The rounded edge: a disc of 1.5 and the quarter ring around it.
    const double rounded = pi * 1.5 * 1.5 * 0.5 + 2 * pi * (1.5 * pi * 0.25 / 4 + 0.125 / 3);
    CHECK(room - 20 * 20 * 1.6 == Catch::Approx(foot + shank + collar + rounded + neck + head).epsilon(0.02));
    CHECK(back->max[2] == Catch::Approx(1.6 + 7).margin(0.01));
    std::filesystem::remove(path);
}

TEST_CASE("Holes that run into each other or over the edge leave a proper solid of the board", "[3d][step]") {
    if (!step::available()) {
        SUCCEED("This build has no Open CASCADE");
        return;
    }
    Board board;
    board.setRectangularOutline(fromMm(30), fromMm(20));
    const auto hole = [&](double x, double y, double drill) { board.vias.push_back({0, {fromMm(x), fromMm(y)}, fromMm(drill + 0.4), fromMm(drill)}); };
    hole(10, 10, 2);
    hole(11.2, 10, 2);     // over the one before
    hole(10, 10.1, 1);     // inside it
    hole(20, 0, 2);        // half of it off the board
    hole(20, 10, 2);       // on its own
    board.cutouts.push_back({{fromMm(24), fromMm(4)}, {fromMm(28), fromMm(4)}, {fromMm(28), fromMm(8)}, {fromMm(24), fromMm(8)}});
    hole(24, 6, 1);        // half of it in the cut-out
    const std::string path = (std::filesystem::temp_directory_path() / "ctrleda-overlap.step").string();
    CHECK(step::writeBoardStep(board, path, false).holes == 7);
    const auto back = step::readStep(path);
    const double pi = 3.14159265358979, lens = 2 * std::acos(0.6) - 0.6 * std::sqrt(4 - 1.44);
    const double left = 30 * 20 - (2 * pi - lens) - pi / 2 - pi - 16 - pi * 0.25 / 2;
    CHECK(volumeOf(*back) == Catch::Approx(left * 1.6).epsilon(0.0005));
    const SolidModel model = findSurfaces(*back);
    REQUIRE(model.bodies.size() == 1);
    CHECK(model.bodies[0].closed);
    std::filesystem::remove(path);
}
