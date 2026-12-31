// motion <art 0/1> <quality or level> <file>
// How much of what changes from frame to frame is really something that moves? For every frame, looks for the shift of
// the whole picture, and of each block of it, that explains the most of the next one.
#include "../src/Converter.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::string name = argv[3], error;
    auto source = pix::load(std::wstring(name.begin(), name.end()), error);
    if (!error.empty()) return std::printf("%s\n", error.c_str()), 1;
    pix::Options options;
    options.pixelArt = std::atoi(argv[1]) != 0;
    if (options.pixelArt) options.quality = static_cast<float>(std::atof(argv[2]));
    else options.autoLevel = static_cast<float>(std::atof(argv[2]));
    auto r = pix::convert(source, options);
    if (!r.error.empty()) return std::printf("%s\n", r.error.c_str()), 1;
    int const w = r.width, h = r.height, frames = static_cast<int>(r.pictures.size()), reach = 10;
    // An edge pixel differs from its left or upper neighbor. Flat areas match under any shift, so only these say something.
    double changed = 0, whole = 0, blocks = 0;
    int shifts = 0;
    for (int f = 0; f < frames; f++) {
        auto const &a = r.pictures[f], &b = r.pictures[(f + 1) % frames];
        auto at = [&](std::vector<int> const& p, int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? -2 : p[y * w + x]; };
        auto wrong = [&](int x1, int y1, int x2, int y2, int dx, int dy) {
            int n = 0;
            for (int y = y1; y < y2; y++) {
                for (int x = x1; x < x2; x++) n += at(b, x, y) != at(a, x - dx, y - dy);
            }
            return n;
        };
        int still = wrong(0, 0, w, h, 0, 0), best = still;
        bool moved = false;
        for (int dy = -reach; dy <= reach; dy++) {
            for (int dx = -reach; dx <= reach; dx++) {
                if (int n = wrong(0, 0, w, h, dx, dy); n < best) best = n, moved = true;
            }
        }
        changed += still, whole += best, shifts += moved;
        int const size = 16;
        for (int y = 0; y < h; y += size) {
            for (int x = 0; x < w; x += size) {
                int x2 = std::min(w, x + size), y2 = std::min(h, y + size), own = wrong(x, y, x2, y2, 0, 0), least = own;
                for (int dy = -reach; dy <= reach && least; dy++) {
                    for (int dx = -reach; dx <= reach; dx++) least = std::min(least, wrong(x, y, x2, y2, dx, dy) + 2);
                }
                blocks += least;
            }
        }
    }
    std::printf("%d frames, %.1f%% changes per frame | whole picture shifts: %.0f%% less change, in %d frames | each 16x16 block on its own: %.0f%% less\n", frames, changed * 100 / frames / w / h,
        changed ? 100 - whole * 100 / changed : 0., shifts, changed ? 100 - blocks * 100 / changed : 0.);
}
