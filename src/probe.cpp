#include "dynamic_terrain/world.hpp"
#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

double number(std::string_view s) {
    double value;
    auto result = std::from_chars(s.begin(), s.end(), value);
    if (result.ec != std::errc{} || result.ptr != s.end()) throw std::invalid_argument("invalid coordinate");
    return value;
}

int main(int argc, char** argv) try {
    if (argc < 4 || argc % 2) throw std::invalid_argument("terrain-probe terrain.json NORTH EAST [NORTH EAST ...]");
    dynamic_terrain::StreamOptions local;
    local.offline = true;
    local.cache.clear();
    dynamic_terrain::World world(dynamic_terrain::load_config(argv[1]), local);
    std::cout << std::setprecision(15) << "north,east,x,y,dem_m,up_m,msl_m,normal_n,normal_e,normal_d\n";
    for (int i = 2; i < argc; i += 2) {
        const double n = number(argv[i]), e = number(argv[i+1]);
        const auto key = world.key(n, e);
        const auto hit = world.sample(n, e);
        std::cout << n << ',' << e << ',' << key.x << ',' << key.y << ','
                  << world.datum() + hit.height << ',' << hit.height << ',' << world.config().altitude + hit.height;
        for (auto v : hit.normal_ned) std::cout << ',' << v;
        std::cout << '\n';
    }
} catch (const std::exception& e) {
    std::cerr << "terrain-probe: " << e.what() << '\n';
    return 1;
}
