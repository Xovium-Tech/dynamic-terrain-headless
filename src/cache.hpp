#pragma once
#include "dynamic_terrain/world.hpp"

namespace dynamic_terrain::detail {
Key locate(double lat_rad, double lon_rad, int count);
std::filesystem::path tile_path(const Config& cfg, Key k, int z, bool dem);
}
