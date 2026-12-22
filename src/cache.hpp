#pragma once
#include "dynamic_terrain/world.hpp"
#include <vector>

namespace dynamic_terrain::detail {
Key locate(double lat_rad, double lon_rad, int count, Key* near_edge = nullptr);
std::filesystem::path tile_path(const Config& cfg, Key k, int z, bool dem);
std::string expand(std::string pattern, Key k, int zoom);
bool valid_dem(const std::vector<unsigned char>& bytes);
bool valid_imagery(const std::vector<unsigned char>& bytes);
bool image_available(const std::filesystem::path& file);

class TileStore {
public:
    TileStore(const Config& cfg, StreamOptions options);
    ~TileStore();
    std::filesystem::path path(Key k, int z, bool dem) const;
    const std::filesystem::path& cache() const { return overlay_.cache; }
    void require(Key center);
    bool repair(Key k);
    bool follow(Key k, Key near_edge);
    bool loading() const;
    double wait_seconds() const;
private:
    struct Layer;
    const Config& cfg_;
    Config overlay_;
    StreamOptions options_;
    std::unique_ptr<Layer> elevations_, imagery_;
};
}
