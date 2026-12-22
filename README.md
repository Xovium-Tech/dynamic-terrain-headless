# Dynamic Terrain Headless

Dynamic Terrain Headless is a C++20 library for terrain queries in a simulator. Given local coordinates, it returns the ground height and the unit normal of the triangle under the point. A renderer can use the same mesh. Run `terrain-probe` as a standalone process or link the library into a physics engine with CMake. Terrain queries run without a graphics driver, Unreal Engine, Gazebo or PX4.

## Build and sample elevations

On Linux, install CMake 3.20 or later, a C++20 compiler, pkg-config, libpng and json-c. The tests require Python 3. The Ubuntu development packages are `libpng-dev` and `libjson-c-dev`.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure

# Sample the starting point, then 50 m and 1 km north of it
build/terrain-probe examples/terrain.json 0 0 50 0 1000 0
```

The tests generate their own PNG files and run offline. The [example configuration](examples/terrain.json) uses the shared cache of an adjacent Xovium installation. Set `origin` and `cache` for your site. Relative paths resolve from the directory containing the JSON file. The repository excludes map data.

## Use the library

```cmake
add_subdirectory(../dynamic-terrain-headless terrain-headless)
target_link_libraries(my_sim PRIVATE DynamicTerrain::Headless)
```

```cpp
#include <dynamic_terrain/world.hpp>

dynamic_terrain::World world(dynamic_terrain::load_config("terrain.json"));
auto surface = world.sample(50.0, 0.0);
double ground_msl = world.config().altitude + surface.height;
auto normal = surface.normal_ned;
auto grid = world.grid(world.key(50.0, 0.0));
```

- `sample(north, east)` takes distances in metres. The local GPS approximation uses a radius of 6,378,137 m and scales longitude at the starting latitude. Tile coordinates follow the XYZ Web Mercator convention.
- The library decodes Terrarium RGB values as `256 × R + G + B / 256 − 32768`. It accepts 256 × 256 PNGs with 8-bit RGB or RGBA channels. Missing, corrupt or transparent elevation data produces an error identifying the tile path.
- Each `Grid` has 257 × 257 vertices. The outer vertices use pixels from adjacent tiles. Rows run from north to south and columns from west to east. A northeast-to-southwest diagonal splits each cell. The plane of the triangle containing the sample point determines the height and normal.
- `Grid::dem` and `Grid::sample` return raw elevation. `World::sample` subtracts `world.datum()`, so the local height at the start is zero and the height above mean sea level is `origin.altitude`. The normal points away from the surface. On level ground it is `(0, 0, −1)` in north-east-down (NED) coordinates.
- New grids load as the aircraft moves. Use one `World` per thread. Each instance caches up to 24 rasters and 6 grids. An external `shared_ptr<const Grid>` keeps a grid alive until the reference is released. For concurrent reads, create another `World` with the same configuration.
- `terrain.json` uses `schema = 1`. Supported ranges are 1–22 for zoom, 0–8 for radius and up to 85° north or south for the starting latitude. The model assumes local flights that do not cross the antimeridian.

## Compatibility and source credits

The library reads Dynamic Terrain paths `elevation/terrarium_<id>/z/x/y.png` and `imagery/custom_<id>/z/x/y.jpg`, as well as the compact cache layout `<URL id>/z/x/y.ext`. Source IDs use FNV-1a. Without URLs, the directories are `elevation/terrarium` and `imagery/custom`. Supported imagery extensions are `jpg`, `jpeg` and `png`.
