#include "dynamic_terrain/world.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <png.h>

using namespace dynamic_terrain;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Fixture {
    fs::path path;
    Fixture() {
        auto pattern = (fs::temp_directory_path()/"terrain-test-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::runtime_error("cannot create test directory");
        path = pattern;
    }
    ~Fixture() { std::error_code ec; fs::remove_all(path, ec); }
};

void settle(const World& world) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (world.loading()) {
        check(std::chrono::steady_clock::now() < deadline, "prefetch did not complete");
        std::this_thread::sleep_for(5ms);
    }
}

int count(const fs::path& path) {
    int tiles = 0;
    for (const auto& file : fs::recursive_directory_iterator(path))
        if (file.path().extension() == ".png") ++tiles;
    return tiles;
}
}

int main() try {
    Fixture fixture;
    const auto source = fixture.path/"source";
    auto tile = [&](int z, int x, int y) {
        const auto dir = source/std::to_string(z)/std::to_string(x);
        fs::create_directories(dir);
        const auto file = dir/(std::to_string(y)+".png");
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = image.height = 256;
        image.format = PNG_FORMAT_RGB;
        const std::vector<unsigned char> data(256*256*3, 128);
        check(png_image_write_to_file(&image, file.c_str(), false, data.data(), 0, nullptr), "test PNG");
    };
    for (int x=6; x<=11; ++x) for (int y=6; y<=10; ++y) tile(4,x,y);
    for (int x=14; x<=17; ++x) for (int y=14; y<=17; ++y) tile(5,x,y);
    const auto url = "file://" + source.string() + "/{z}/{x}/{y}.png";
    const Config cfg{0,0,500,4,1,fixture.path/"shared",url,url,"png",5};
    StreamOptions options;
    options.cache = fixture.path/"private";
    {
        World aircraft(cfg, options);
        settle(aircraft);
        check(count(options.cache/"elevation")==25, "missing DEM halo");
        check(!fs::exists(options.cache/"imagery"), "headless read imagery");
        const auto east = aircraft.grid({8,8})->east.back() + 1;
        check(aircraft.follow(0,east), "did not shift east");
        settle(aircraft);
        check(count(options.cache/"elevation")==30, "overlap downloaded incorrectly");
        const auto waited = aircraft.wait_seconds();
        check(aircraft.sample(0,east).height == 0 && aircraft.wait_seconds() == waited, "miss after prefetch");
    }
    options.imagery = true;
    {
        World aircraft(cfg, options);
        settle(aircraft);
        check(count(options.cache/"imagery")==9+16, "missing imagery near the four-tile corner");
        check(aircraft.wait_seconds()==0, "mandatory wait on warm cache");
        auto visual = aircraft.viewer();
        check(!visual.loading() && !visual.imagery({14,14},5).empty(), "passive reader ignored overlay");
    }
    check(!fs::exists(cfg.cache), "mutated shared source cache");
    fs::rename(source, fixture.path/"disconnected");
    options.offline = true;
    World offline(cfg, options);
    check(!offline.loading() && offline.sample(0,0).height == 0, "offline reuse");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
