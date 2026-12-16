#include "light_grid.hpp"
#include "point_lights.hpp"
#include <numeric>

int main() {
    auto lights = readPointLights("results/night/bistro.lights");
    const auto grid = vera::LightGrid::build(lights, 128ull << 20);
    std::vector<unsigned> lengths;
    auto cells = grid[4] * grid[5] * grid[6];
    for (unsigned i = 0; i < cells; ++i) {
        auto n = grid[grid[7] / 4 + 2 * i + 1];
        if (n)
            lengths.push_back(n);
    }
    std::sort(lengths.begin(), lengths.end());
    puts("lights,cell_metres,x,y,z,cells,nonempty,bytes,mean_nonempty,median_nonempty,p95_nonempty,max_"
         "lights");
    printf("%zu,%.2f,%u,%u,%u,%u,%zu,%zu,%.3f,%u,%u,%u\n", lights.size(), 1.0 / std::bit_cast<float>(grid[3]),
           grid[4], grid[5], grid[6], cells, lengths.size(), grid.size() * 4,
           std::accumulate(lengths.begin(), lengths.end(), 0.) / lengths.size(), lengths[lengths.size() / 2],
           lengths[lengths.size() * 95 / 100], lengths.back());
}
