#pragma once

#include <array>
#include <compare>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace dynamic_terrain {
struct Config {
    double latitude, longitude, altitude;
    int zoom, radius;
    std::filesystem::path cache;
    std::string elevation_url, imagery_url, imagery_extension;
    int imagery_zoom = 0; // 0 selects up to zoom+2 near the aircraft
};
Config load_config(const std::filesystem::path& terrain_json);

struct Key {
    int x, y;
    auto operator<=>(const Key&) const = default;
};

// Height increases upward. Grid::sample gives raw DEM metres, World::sample
// gives local metres above the configured origin. Normal points out of the
// ground, expressed in world North/East/Down coordinates.
struct Surface {
    double height;
    std::array<double, 3> normal_ned;
};

struct Grid {
    static constexpr int cells = 256, side = cells + 1;
    Key key;
    std::array<double, side> north, east; // row 0 is north, column 0 is west
    std::array<float, side * side> dem;   // raw metres, north-west first
    // Each cell is split along the NE--SW diagonal.
    Surface sample(double n, double e) const;
};

struct StreamOptions {
    std::filesystem::path cache = ".cache/terrain"; // writable, separate from Config::cache
    bool offline = false;
    bool imagery = false;
    std::function<bool()> interrupted; // called on the physics thread during mandatory waits
};

// One reader per thread. Grid handles remain valid after LRU eviction.
// The original Config::cache is always read-only.
class World {
public:
    explicit World(Config config, StreamOptions options = {});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    const Config& config() const;
    Key key(double north, double east) const;
    std::shared_ptr<const Grid> grid(Key key);
    double datum() const; // subtract this from Grid::dem for local UP
    Surface sample(double north, double east);
    // Update the prefetch window from the aircraft centre, independent of wheel probes.
    bool follow(double north, double east); // true if the requested window changed
    bool loading() const; // safe to poll from the viewer
    double wait_seconds() const; // cumulative mandatory waits on the physics thread
    World viewer() const; // passive reader of the same two caches, with its own LRU
    // Optional high resolution imagery for a visual client. Empty if absent.
    std::filesystem::path imagery(Key key, int zoom) const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
