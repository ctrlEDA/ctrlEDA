#pragma once

#include <cstdint>
#include <vector>

#include "ctrleda/core/Mechanical.h"
#include "ctrleda/core/Model3d.h"

// The surfaces a 3D model was made of, found again in its triangles: flat faces, cylinders, cones, spheres and the
// rings of rounded edges, with straight and round edges between them. A library keeps models as triangles; a
// mechanical CAD program wants a hole it can put an axis into. Needs no geometry kernel. Millimetres.

namespace ctrleda::core {

struct Surface3 {
    enum class Kind { Plane, Cylinder, Cone, Sphere, Torus };
    Kind kind = Kind::Plane;
    Vec3 origin;           // a point of the plane, of the axis; the apex of a cone, the middle of a sphere or torus
    Vec3 axis{0, 0, 1};    // the normal of a plane (away from the body); a cone opens along it
    double radius = 0;     // of a cylinder, sphere, or the large one of a torus
    double second = 0;     // the small radius of a torus; half the opening angle of a cone, radians
    // How far a point is from the surface (its sign tells the side: positive away from the axis or middle).
    double distance(Vec3 p) const;
    // The way the surface faces at a point: away from the axis, the middle or the ring; of a plane its axis.
    Vec3 normal(Vec3 p) const;
};

// An edge of a face: straight, or an arc counterclockwise about its axis from `from` to `to` (a whole circle when they
// are the same).
struct Edge3 {
    int from = 0, to = 0;   // into SolidModel::points
    bool round = false;
    Vec3 centre, axis;
    double radius = 0;
};

struct Face3 {
    Surface3 surface;
    bool outward = true;       // the surface faces away from the body; false for the inside of a hole
    std::uint32_t colour = 0;
    // Its bounds, the body on the left seen from outside: edges, each with whether it is run from -> to. The outer
    // bound of a plane comes first.
    struct Use {
        int edge = 0;
        bool forward = true;
    };
    std::vector<std::vector<Use>> loops;
};

struct Body3 {
    std::vector<Face3> faces;
    bool closed = false;       // a solid: every edge joins two of its faces
    int hollowOf = -1;         // these are the walls of a hollow inside that body
};

struct SolidModel {
    std::vector<Vec3> points;
    std::vector<Edge3> edges;
    std::vector<Body3> bodies;
};

SolidModel findSurfaces(const Mesh3& mesh);

}  // namespace ctrleda::core
