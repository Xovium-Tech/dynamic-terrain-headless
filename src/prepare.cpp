#include "cache.hpp"
#include "dynamic_terrain/core/DownloadCache.hh"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
using namespace dynamic_terrain;

namespace {
std::string expand(std::string pattern, Key k, int zoom) {
    if (!pattern.starts_with("https://") && !pattern.starts_with("file://"))
        throw std::invalid_argument("fetch requires HTTPS or file:// XYZ templates");
    auto replace = [&](const char* marker, int value) {
        auto i = pattern.find(marker);
        if (i == std::string::npos) throw std::invalid_argument("missing XYZ placeholder");
        pattern.replace(i, 3, std::to_string(value));
    };
    replace("{x}", k.x);
    replace("{y}", k.y);
    replace("{z}", zoom);
    return pattern;
}

void save_config(const Config& cfg, const fs::path& dir) {
    // Whitelist the offline fields. Source URLs may contain private credentials.
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(dir/"terrain.tmp");
    out << std::setprecision(17)
        << "{\n  \"schema\": 1,\n  \"origin\": {\"latitude\": " << cfg.latitude
        << ", \"longitude\": " << cfg.longitude << ", \"altitude\": " << cfg.altitude
        << "},\n  \"cache\": \"tiles\",\n  \"zoom\": " << cfg.zoom << ", \"radius\": " << cfg.radius
        << ",\n  \"imagery_extension\": \"" << cfg.imagery_extension << "\"\n}\n";
    out.close();
    fs::rename(dir/"terrain.tmp", dir/"terrain.json");
}
}

int main(int argc, char** argv) try {
    if (argc < 3) throw std::invalid_argument("terrain-prepare terrain.json NEW_DIRECTORY [--imagery] [--fetch]");
    bool images = false, fetch = false;
    for (int i=3; i<argc; ++i) {
        const std::string_view flag(argv[i]);
        if (flag == "--imagery") images = true;
        else if (flag == "--fetch") fetch = true;
        else throw std::invalid_argument("unknown option");
    }
    const auto source = load_config(argv[1]);
    const auto dir = fs::weakly_canonical(fs::absolute(argv[2]));
    const auto relative = dir.lexically_relative(fs::weakly_canonical(source.cache));
    if (relative.empty() || *relative.begin() != ".." || fs::exists(dir))
        throw std::invalid_argument("choose a new directory outside the source cache");
    auto output = source;
    output.cache = dir/"tiles";
    output.elevation_url.clear();
    output.imagery_url.clear();
    constexpr double rad = std::numbers::pi / 180;
    const int count = 1 << source.zoom, radius = source.radius;
    const auto center = detail::locate(source.latitude*rad, source.longitude*rad, count);
    std::vector<DownloadRequest> requests;
    auto add = [&](Key k, bool dem) {
        const auto src = detail::tile_path(source, k, source.zoom, dem);
        const auto dest = detail::tile_path(output, k, output.zoom, dem);
        std::string url;
        if (fs::is_regular_file(src)) url = src.string();
        else if (fetch) url = expand(dem ? source.elevation_url : source.imagery_url, k, source.zoom);
        else throw std::runtime_error("missing cached tile: " + src.string());
        const bool png = dem || output.imagery_extension == "png";
        requests.push_back({dem ? "DEM" : "IMG", url, dest, [png](const auto& data) {
            return data.size() > 8 && (png ? data[0]==137 && data[1]=='P' && data[2]=='N' && data[3]=='G'
                                           : data[0]==255 && data[1]==216 && data[2]==255);
        }});
    };
    for (int y=-radius-1; y<=radius+1; ++y) for (int x=-radius-1; x<=radius+1; ++x) {
        const Key k{center.x+x, center.y+y};
        if (k.x<0 || k.x>=count || k.y<0 || k.y>=count)
            throw std::invalid_argument("requested region exceeds the XYZ world");
        add(k, true);
        if (images && std::max(std::abs(x),std::abs(y)) <= radius) add(k, false);
    }
    if (!fs::create_directories(dir)) throw std::runtime_error("cannot create output directory");
    DownloadCacheOptions options;
    options.maxResponseBytes = 1024*1024;
    DownloadCache cache(options);
    std::vector<fs::path> failed;
    const auto stats = cache.Ensure(requests, &failed);
    if (!failed.empty()) throw std::runtime_error("cannot prepare " + failed.front().string());
    if (stats.failed || stats.cancelled || stats.cached+stats.downloaded != requests.size())
        throw std::runtime_error("incomplete tile set");
    // Make the package discoverable only after verifying all collision grids.
    World check(output);
    for (int y=-radius; y<=radius; ++y) for (int x=-radius; x<=radius; ++x)
        check.grid({center.x+x,center.y+y});
    save_config(output, dir);
    std::cout << requests.size() << " tiles ready in " << dir/"terrain.json" << '\n';
} catch (const std::exception& e) {
    std::cerr << "terrain-prepare: " << e.what() << '\n';
    return 1;
}
