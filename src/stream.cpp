#include "cache.hpp"
#include "dynamic_terrain/core/DownloadCache.hh"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csetjmp>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <syncstream>
#include <thread>
#include <jpeglib.h>
#include <png.h>

namespace dynamic_terrain::detail {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

std::string expand(std::string pattern, Key k, int zoom) {
    if (!pattern.starts_with("https://") && !pattern.starts_with("http://") && !pattern.starts_with("file://"))
        throw std::invalid_argument("terrain source requires an HTTP(S) or file:// XYZ template");
    auto replace = [&](const char* marker, int value) {
        auto i = pattern.find(marker);
        if (i == std::string::npos) throw std::invalid_argument("missing XYZ placeholder");
        do {
            pattern.replace(i, 3, std::to_string(value));
            i = pattern.find(marker, i);
        } while (i != std::string::npos);
    };
    replace("{x}", k.x);
    replace("{y}", k.y);
    replace("{z}", zoom);
    return pattern;
}

namespace {
constexpr std::size_t max_bytes = 1024*1024;
struct JpegErrors {
    jpeg_error_mgr base;
    std::jmp_buf recovery;
};

bool valid_jpeg(const std::vector<unsigned char>& bytes) {
    jpeg_decompress_struct jpeg{};
    JpegErrors errors{};
    jpeg.err = jpeg_std_error(&errors.base);
    errors.base.error_exit = [](j_common_ptr c) {
        std::longjmp(reinterpret_cast<JpegErrors*>(c->err)->recovery, 1);
    };
    errors.base.output_message = [](j_common_ptr) {};
    if (setjmp(errors.recovery)) {
        jpeg_destroy_decompress(&jpeg);
        return false;
    }
    jpeg_create_decompress(&jpeg);
    jpeg_mem_src(&jpeg, bytes.data(), bytes.size());
    bool ok = jpeg_read_header(&jpeg, TRUE) == JPEG_HEADER_OK &&
              jpeg.image_width == 256 && jpeg.image_height == 256;
    if (ok) {
        jpeg.out_color_space = JCS_RGB;
        jpeg_start_decompress(&jpeg);
        JSAMPLE row[256 * 3];
        JSAMPROW rows[] = {row};
        while (jpeg.output_scanline < jpeg.output_height) jpeg_read_scanlines(&jpeg, rows, 1);
        ok = jpeg_finish_decompress(&jpeg) && !errors.base.num_warnings;
    }
    jpeg_destroy_decompress(&jpeg);
    return ok;
}

bool present(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return false;
    const auto n = fs::file_size(file, ec);
    return !ec && n && n <= max_bytes;
}

DownloadCacheOptions limits(bool elevation) {
    DownloadCacheOptions options;
    options.concurrency = elevation ? 6 : 4;
    options.perHost = elevation ? 4 : 2;
    options.maxResponseBytes = max_bytes;
    options.timeoutMs = 4000;
    options.retries = 2;
    options.userAgent = "Xovium-Dynamic-Terrain/0.2";
    return options;
}
}

bool valid_imagery(const std::vector<unsigned char>& bytes) {
    if (bytes.size() < 8) return false;
    if (png_sig_cmp(bytes.data(), 0, 8)) return bytes[0]==255 && bytes[1]==216 && valid_jpeg(bytes);
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, bytes.data(), bytes.size())) return false;
    bool ok = img.width == 256 && img.height == 256;
    if (ok) {
        img.format = PNG_FORMAT_RGBA;
        std::vector<unsigned char> data(PNG_IMAGE_SIZE(img));
        ok = png_image_finish_read(&img, nullptr, data.data(), 0, nullptr);
    }
    png_image_free(&img);
    return ok;
}

bool image_available(const fs::path& file) {
    if (!present(file)) return false;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    if (size <= 0 || size > std::streamoff(max_bytes)) return false;
    in.seekg(0);
    std::vector<unsigned char> data(size);
    return in.read(reinterpret_cast<char*>(data.data()), size) && valid_imagery(data);
}

// Elevation and imagery have independent transfer slots. Mandatory DEM requests
// join the prefetch batch by path, with priority over the speculative ring.
struct TileStore::Layer {
    const TileStore& store;
    const Config& cfg;
    const bool dem;
    DownloadCache transport;
    double waited = 0;
    using Window = std::pair<Key, Key>;
    std::optional<Window> last; // written only by the aircraft thread
    std::mutex mutex;
    std::condition_variable_any wake;
    Window target{};
    std::atomic_uint64_t generation{0}, finished{0};
    std::jthread worker;

    Layer(const TileStore& owner, bool elevation)
        : store(owner), cfg(owner.cfg_), dem(elevation), transport(limits(dem)),
          worker([this](std::stop_token stop) { run(stop); }) {}

    bool follow(Key center, Key edge) {
        Window window{center, edge};
        if (last == window) return false;
        last = window;
        {
            std::lock_guard lock(mutex);
            target = window;
            ++generation;
        }
        wake.notify_one();
        return true;
    }

    DownloadRequest request(Key k, int zoom) const {
        return {dem ? "DEM" : "IMG", expand(dem ? cfg.elevation_url : cfg.imagery_url, k, zoom),
                tile_path(store.overlay_, k, zoom, dem), dem ? valid_dem : valid_imagery};
    }

    std::vector<DownloadRequest> missing(Key center, int radius) const {
        std::vector<DownloadRequest> result;
        const int count = 1 << cfg.zoom;
        for (int r=0; r<=radius; ++r) {
            for (int y=-r; y<=r; ++y) for (int x=-r; x<=r; ++x) {
                if (std::max(std::abs(x),std::abs(y)) != r) continue;
                Key k{center.x+x, center.y+y};
                if (dem) {
                    k.x = (k.x%count + count)%count;
                    k.y = std::clamp(k.y, 0, count-1);
                } else if (k.x < 0 || k.x >= count || k.y < 0 || k.y >= count) continue;
                const auto file = store.path(k, cfg.zoom, dem);
                if (!(dem ? present(file) : image_available(file))) result.push_back(request(k, cfg.zoom));
            }
        }
        return result;
    }

    std::vector<DownloadRequest> refinement(Key center) const {
        std::vector<DownloadRequest> result;
        const int zoom = cfg.imagery_zoom ? cfg.imagery_zoom : std::min(22, cfg.zoom+2);
        if (zoom == cfg.zoom || !image_available(store.path(center, cfg.zoom, false))) return result;
        const int n = 1 << (zoom-cfg.zoom);
        for (int y=0; y<n; ++y) for (int x=0; x<n; ++x) {
            const Key at{center.x*n+x, center.y*n+y};
            if (!image_available(store.path(at, zoom, false))) result.push_back(request(at, zoom));
        }
        return result;
    }

    void require(std::vector<DownloadRequest> jobs) {
        if (jobs.empty()) return;
        std::vector<fs::path> failed;
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        const auto& interrupt = store.options_.interrupted;
        const auto stats = transport.Ensure(jobs, &failed, [&] {
            return (interrupt && interrupt()) || std::chrono::steady_clock::now() > deadline;
        }, 100);
        waited += stats.elapsedSec;
        if (!failed.empty() || stats.failed || stats.cancelled) {
            const auto& path = failed.empty() ? jobs.front().path : failed.front();
            throw std::runtime_error("required elevation tile unavailable or invalid: " + path.string());
        }
        std::osyncstream(std::clog) << "TERRAIN required DEM=" << jobs.size()
            << " retries=" << stats.retries << " wait_s=" << stats.elapsedSec << '\n';
    }

    void run(std::stop_token stop) {
        const int radius = dem ? std::max(1, cfg.radius)+1 : std::min(cfg.radius, 3);
        std::uint64_t current = 0;
        while (!stop.stop_requested()) {
            Key center, edge;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, stop, [&] { return generation != current; });
                if (stop.stop_requested()) break;
                center = target.first;
                edge = target.second;
                current = generation;
            }
            try {
                auto cancelled = [&] { return stop.stop_requested() || generation != current; };
                auto fetch = [&](const std::vector<DownloadRequest>& jobs, const char* label) {
                    if (jobs.empty() || cancelled()) return;
                    auto stats = transport.Ensure(jobs, nullptr, cancelled, 0);
                    if (!cancelled())
                        std::osyncstream(std::clog) << "TERRAIN prefetch " << label
                            << " center=" << center.x << ',' << center.y << " downloaded=" << stats.downloaded
                            << " failed=" << stats.failed << " retries=" << stats.retries << '\n';
                };
                fetch(missing(center, radius), dem ? "DEM" : "IMG");
                if (!dem && !cancelled()) {
                    fetch(refinement(center), "IMG detail");
                    if (edge.x != center.x && !cancelled()) fetch(refinement({edge.x, center.y}), "IMG edge");
                    if (edge.y != center.y && !cancelled()) fetch(refinement({center.x, edge.y}), "IMG edge");
                    if (edge.x != center.x && edge.y != center.y && !cancelled()) fetch(refinement(edge), "IMG corner");
                }
            } catch (const std::exception& e) {
                std::osyncstream(std::clog) << "TERRAIN prefetch: " << e.what() << '\n';
            }
            finished = current;
        }
    }

    bool loading() const { return finished.load() != generation.load(); }
};

TileStore::TileStore(const Config& cfg, StreamOptions options)
    : cfg_(cfg), overlay_(cfg), options_(std::move(options)) {
    overlay_.cache = options_.cache;
    if (!overlay_.cache.empty()) overlay_.cache = fs::weakly_canonical(fs::absolute(overlay_.cache));
    if (options_.offline || (cfg.elevation_url.empty() && (!options_.imagery || cfg.imagery_url.empty()))) return;
    if (overlay_.cache.empty()) throw std::invalid_argument("missing terrain download cache");
    const auto source = fs::weakly_canonical(fs::absolute(cfg.cache));
    const auto relative = overlay_.cache.lexically_relative(source);
    if (relative.empty() || *relative.begin() != "..")
        throw std::invalid_argument("use a separate writable terrain cache outside the source cache");
    if (!cfg.elevation_url.empty()) elevations_ = std::make_unique<Layer>(*this, true);
    if (options_.imagery && !cfg.imagery_url.empty()) imagery_ = std::make_unique<Layer>(*this, false);
}
TileStore::~TileStore() = default;

fs::path TileStore::path(Key k, int z, bool dem) const {
    // Portable maps with no URL are self-contained and cannot accidentally
    // pick up files from another provider.
    if (!overlay_.cache.empty() && !(dem ? cfg_.elevation_url : cfg_.imagery_url).empty()) {
        auto file = tile_path(overlay_, k, z, dem);
        if (present(file)) return file;
    }
    return tile_path(cfg_, k, z, dem);
}
void TileStore::require(Key k) {
    if (elevations_) elevations_->require(elevations_->missing(k, 1));
}
bool TileStore::repair(Key k) {
    if (!elevations_) return false;
    auto job = elevations_->request(k, cfg_.zoom);
    elevations_->transport.InvalidateValidation(job.path);
    elevations_->require({job});
    return true;
}
bool TileStore::follow(Key k, Key near_edge) {
    const bool terrain = elevations_ && elevations_->follow(k, k);
    const bool detail = cfg_.radius && cfg_.imagery_zoom != cfg_.zoom;
    const bool visual = imagery_ && imagery_->follow(k, detail ? near_edge : k);
    return terrain || visual;
}
bool TileStore::loading() const {
    return (elevations_ && elevations_->loading()) || (imagery_ && imagery_->loading());
}
double TileStore::wait_seconds() const { return elevations_ ? elevations_->waited : 0; }
}
