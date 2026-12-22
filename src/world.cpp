#include "cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <list>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <json-c/json.h>
#include <png.h>

namespace dynamic_terrain {
namespace fs = std::filesystem;
namespace {
constexpr int N = Grid::cells;
constexpr double pi = std::numbers::pi, rad = pi / 180, earth = 6378137.;
constexpr double latitude_limit = 85.0511287798066;

void validate(const Config& cfg) {
    if (!std::isfinite(cfg.latitude) || std::abs(cfg.latitude) > 85 ||
        !std::isfinite(cfg.longitude) || std::abs(cfg.longitude) >= 180 ||
        !std::isfinite(cfg.altitude) || cfg.zoom < 1 || cfg.zoom > 22 ||
        cfg.radius < 0 || cfg.radius > 8 || cfg.cache.empty() ||
        (cfg.imagery_zoom != 0 && (cfg.imagery_zoom < cfg.zoom || cfg.imagery_zoom > std::min(22, cfg.zoom+2))) ||
        (cfg.imagery_extension != "png" && cfg.imagery_extension != "jpg" && cfg.imagery_extension != "jpeg"))
        throw std::invalid_argument("invalid Dynamic Terrain origin, zoom, radius, cache or image format");
}

// Same persistent keys as Dynamic Terrain's TerrainCacheNamespace and the
// compact XYZ cache. Source URLs never appear in file names.
std::string fingerprint(const std::string& input, bool padded) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : input) { hash ^= c; hash *= 1099511628211ULL; }
    std::ostringstream s;
    s << std::hex << std::setfill('0') << std::setw(padded ? 16 : 0) << hash;
    return s.str();
}
}

fs::path detail::tile_path(const Config& cfg, Key k, int z, bool dem) {
    const auto& url = dem ? cfg.elevation_url : cfg.imagery_url;
    const std::string ext = dem ? "png" : cfg.imagery_extension;
    std::string provider = dem ? "terrarium" : "custom";
    const auto relative = fs::path(std::to_string(z)) / std::to_string(k.x) / (std::to_string(k.y) + "." + ext);
    if (!url.empty()) provider += "_" + fingerprint(provider + "\n" + url + "\n" + ext, true);
    auto path = cfg.cache / (dem ? "elevation" : "imagery") / provider / relative;
    if (!url.empty() && !fs::exists(path)) {
        auto compact = cfg.cache / fingerprint(url, false) / relative;
        if (fs::exists(compact)) return compact;
    }
    return path;
}

namespace {
using Raster = std::array<float, N*N>;

// Terrarium stores numbers in RGB bytes. A colour-managed decode (gamma,
// display profile, premultiplied alpha) would corrupt those numbers.
bool decode(FILE* file, Raster& raster) {
    auto* png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) return false;
    auto* info = png_create_info_struct(png);
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        return false;
    }
    png_set_user_limits(png, N, N);
    png_init_io(png, file);
    png_read_png(png, info, PNG_TRANSFORM_IDENTITY, nullptr);
    const int channels = png_get_channels(png, info);
    bool ok = png_get_image_width(png, info) == N && png_get_image_height(png, info) == N &&
              png_get_bit_depth(png, info) == 8 && (channels == 3 || channels == 4) &&
              !png_get_valid(png, info, PNG_INFO_tRNS);
    const auto rows = png_get_rows(png, info);
    for (int y = 0; ok && y < N; ++y) {
        for (int x = 0; x < N; ++x) {
            const auto* rgb = rows[y] + x * channels;
            if (channels == 4 && rgb[3] == 0) { ok = false; break; }
            raster[y*N + x] = rgb[0]*256 + rgb[1] - 32768 + rgb[2]/256.f;
        }
    }
    png_destroy_read_struct(&png, &info, nullptr);
    return ok;
}

std::shared_ptr<Raster> read_dem(const fs::path& path) {
    auto raster = std::make_shared<Raster>();
    auto close = [](FILE* file) { std::fclose(file); };
    std::unique_ptr<FILE, decltype(close)> f(std::fopen(path.c_str(), "rb"), close);
    if (!f) throw std::runtime_error("missing or unreadable elevation tile: " + path.string());
    if (!decode(f.get(), *raster)) throw std::runtime_error("invalid Terrarium tile or no-data: " + path.string());
    return raster;
}

template<class T, int Capacity> struct Cache {
    std::list<std::pair<Key, std::shared_ptr<const T>>> items;
    template<class Loader> std::shared_ptr<const T> get(Key key, Loader load) {
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->first != key) continue;
            items.splice(items.begin(), items, it);
            return items.front().second;
        }
        items.emplace_front(key, load());
        if (items.size() > Capacity) items.pop_back();
        return items.front().second;
    }
};
}

bool detail::valid_dem(const std::vector<unsigned char>& bytes) {
    if (bytes.empty()) return false;
    auto* f = fmemopen(const_cast<unsigned char*>(bytes.data()), bytes.size(), "rb");
    if (!f) return false;
    Raster scratch;
    const bool ok = decode(f, scratch);
    std::fclose(f);
    return ok;
}

Config load_config(const fs::path& path) {
    std::unique_ptr<json_object, decltype(&json_object_put)> root(json_object_from_file(path.c_str()), json_object_put);
    if (!root || !json_object_is_type(root.get(), json_type_object))
        throw std::invalid_argument("cannot read terrain.json: " + path.string());
    auto number = [](json_object* obj, const char* field) {
        auto v = json_object_object_get(obj, field);
        if (!json_object_is_type(v, json_type_double) && !json_object_is_type(v, json_type_int))
            throw std::invalid_argument(std::string("expected numeric ") + field);
        return json_object_get_double(v);
    };
    auto integer = [&](const char* field) {
        auto v = json_object_object_get(root.get(), field);
        if (!json_object_is_type(v, json_type_int)) throw std::invalid_argument(std::string("expected integer ") + field);
        return json_object_get_int(v);
    };
    auto string = [&](const char* field, std::string fallback = {}) {
        json_object* v;
        if (!json_object_object_get_ex(root.get(), field, &v)) return fallback;
        if (!json_object_is_type(v, json_type_string)) throw std::invalid_argument(std::string("expected string ") + field);
        return std::string(json_object_get_string(v));
    };
    auto origin = json_object_object_get(root.get(), "origin");
    if (integer("schema") != 1 || !json_object_is_type(origin, json_type_object))
        throw std::invalid_argument("expected Dynamic Terrain schema 1 and origin");
    Config cfg{number(origin, "latitude"), number(origin, "longitude"), number(origin, "altitude"),
               integer("zoom"), integer("radius"), string("cache"), string("elevation_url"),
               string("imagery_url"), string("imagery_extension", "jpg")};
    json_object* zoom;
    if (json_object_object_get_ex(root.get(), "imagery_zoom", &zoom)) cfg.imagery_zoom = integer("imagery_zoom");
    validate(cfg);
    cfg.cache = fs::absolute(path.parent_path() / cfg.cache).lexically_normal();
    return cfg;
}

Surface Grid::sample(double n, double e) const {
    // Limit only the rounding error at an XYZ boundary.
    if (!(n >= north.back()-1e-6 && n <= north.front()+1e-6 &&
          e >= east.front()-1e-6 && e <= east.back()+1e-6)) throw std::out_of_range("point outside terrain tile");
    const int x = std::clamp(int((e-east[0])/(east[N]-east[0])*N), 0, N-1);
    const int y = std::clamp(int(std::upper_bound(north.begin(), north.end(), n, std::greater<>())-north.begin())-1, 0, N-1);
    const double dn = north[y+1] - north[y], de = east[x+1] - east[x];
    const double u = (e-east[x])/de, v = (n-north[y])/dn;
    const int i = y * side + x;
    const double a = dem[i], b = dem[i+1], c = dem[i+side], d = dem[i+side+1];
    const bool first = u + v <= 1;
    const double du = first ? b-a : d-c, dv = first ? c-a : d-b;
    const double height = first ? a + u*du + v*dv : d + (u-1)*du + (v-1)*dv;
    const double sn = dv/dn, se = du/de;
    const double scale = 1/std::sqrt(1 + sn*sn + se*se);
    return {height, {-sn*scale, -se*scale, -scale}};
}

struct World::Impl {
    Config cfg;
    detail::TileStore store;
    int count;
    double lat, lon, east_scale, datum = 0;
    Cache<Raster, 24> rasters;
    Cache<Grid, 6> grids;

    Impl(Config c, StreamOptions options) : cfg(std::move(c)), store(cfg, std::move(options)),
        count(1 << cfg.zoom), lat(cfg.latitude*rad), lon(cfg.longitude*rad), east_scale(earth*std::cos(lat)) {}

    std::shared_ptr<Grid> build(Key k) {
        store.require(k);
        auto out = std::make_shared<Grid>();
        out->key = k;
        for (int i = 0; i <= N; ++i) {
            const double x = (k.x + double(i)/N) / count, y = (k.y + double(i)/N) / count;
            out->east[i] = (2*pi*x - pi - lon) * east_scale;
            out->north[i] = (std::atan(std::sinh(pi*(1-2*y))) - lat) * earth;
        }
        std::shared_ptr<const Raster> halo[3][3];
        for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) {
            const Key at{(k.x + x-1 + count) % count, std::clamp(k.y + y-1, 0, count-1)};
            halo[y][x] = rasters.get(at, [&] {
                try { return read_dem(store.path(at, cfg.zoom, true)); }
                catch (const std::runtime_error&) {
                    if (!store.repair(at)) throw;
                    return read_dem(store.path(at, cfg.zoom, true));
                }
            });
        }
        // DEM samples live at pixel centres. Each corner therefore averages
        // four adjacent samples, including those from across a tile seam.
        auto pixel = [&](int x, int y) {
            if (k.y == 0 && y < 0) y = 0;
            if (k.y == count-1 && y == N) y = N-1;
            return (*halo[(y+N)/N][(x+N)/N])[((y+N)%N)*N + (x+N)%N];
        };
        for (int y = 0; y <= N; ++y) for (int x = 0; x <= N; ++x)
            out->dem[y*Grid::side + x] = .25f*(pixel(x-1,y-1) + pixel(x,y-1) + pixel(x-1,y) + pixel(x,y));
        return out;
    }
};

World::World(Config cfg, StreamOptions options) {
    validate(cfg);
    p = std::make_unique<Impl>(std::move(cfg), std::move(options));
    p->datum = sample(0,0).height;
    follow(0,0);
}
World::~World() = default;
const Config& World::config() const { return p->cfg; }
double World::datum() const { return p->datum; }
bool World::follow(double n, double e) {
    Key edge;
    const auto k = detail::locate(p->lat + n/earth, p->lon + e/p->east_scale, p->count, &edge);
    return p->store.follow(k, edge);
}
bool World::loading() const { return p->store.loading(); }
double World::wait_seconds() const { return p->store.wait_seconds(); }
World World::viewer() const {
    StreamOptions local;
    local.cache = p->store.cache();
    local.offline = true;
    return World(p->cfg, local);
}

Key World::key(double n, double e) const {
    return detail::locate(p->lat + n/earth, p->lon + e/p->east_scale, p->count);
}

Key detail::locate(double latitude, double longitude, int count, Key* near_edge) {
    if (!(std::abs(latitude) < latitude_limit*rad && std::abs(longitude) < pi))
        throw std::out_of_range("outside local Mercator world");
    const double x = (longitude+pi)/(2*pi)*count;
    const double y = (1-std::asinh(std::tan(latitude))/pi)*.5*count;
    if (near_edge) {
        // Extend the detail footprint into a neighbour before crossing a seam.
        auto neighbor = [count](double v) {
            const double fraction = v - int(v);
            return std::clamp(int(v) + (fraction < .25 ? -1 : fraction > .75 ? 1 : 0), 0, count-1);
        };
        *near_edge = {neighbor(x), neighbor(y)};
    }
    return {int(x), int(y)};
}

std::shared_ptr<const Grid> World::grid(Key k) {
    if (k.x < 0 || k.x >= p->count || k.y < 0 || k.y >= p->count) throw std::out_of_range("invalid XYZ tile");
    return p->grids.get(k, [&] { return p->build(k); });
}

Surface World::sample(double n, double e) {
    auto hit = grid(key(n,e))->sample(n,e);
    hit.height -= p->datum;
    return hit;
}

fs::path World::imagery(Key key, int zoom) const {
    if (zoom < 1 || zoom > 22) throw std::out_of_range("invalid imagery zoom");
    auto path = p->store.path(key, zoom, false);
    return detail::image_available(path) ? path : fs::path{};
}
}
