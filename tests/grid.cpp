#include "dynamic_terrain/world.hpp"
#include <cmath>
#include <stdexcept>

int main() {
    // Deliberately non-coplanar corners distinguish both triangles from a
    // bilinear interpolant. North and east use different spacing.
    dynamic_terrain::Grid grid{};
    for (int i=0; i<grid.side; ++i) {
        grid.north[i] = -2*i;
        grid.east[i] = 3*i;
    }
    grid.dem[0] = 1;
    grid.dem[1] = 4;
    grid.dem[grid.side] = 5;
    grid.dem[grid.side+1] = 17;
    auto check = [&](double n, double e, double h, double dn, double de) {
        const auto hit = grid.sample(n,e);
        const auto& d = hit.normal_ned;
        if (std::abs(hit.height-h) > 1e-10 || std::abs(d[0]/d[2]-dn) > 1e-10 ||
            std::abs(d[1]/d[2]-de) > 1e-10) throw std::runtime_error("invalid terrain triangle");
    };
    check(-.5, .75, 2.75, -2, 1);
    check(-1, 1.5, 4.5, -2, 1);
    check(-1.5, 2.25, 10.75, -6.5, 4);
}
