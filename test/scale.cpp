// scale <level> <most frames> <file>
// Would scale triggers help? Looks for (1) objects that end just when another one of the same color begins, where several of
// them change by the same scaling around one point, and (2) how much of what changes is explained by zooming parts of the picture.
#include "../src/Converter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::string name = argv[3], error;
    auto source = pix::load(std::wstring(name.begin(), name.end()), error);
    if (!error.empty()) return std::printf("%s\n", error.c_str()), 1;
    pix::Options options;
    options.autoLevel = static_cast<float>(std::atof(argv[1])), options.maxFrames = std::atoi(argv[2]);
    auto r = pix::convert(source, options);
    if (!r.error.empty()) return std::printf("%s\n", r.error.c_str()), 1;
    int const w = r.width, h = r.height, frames = static_cast<int>(r.pictures.size());

    // Who begins and ends when. A saving needs at least two that share one trigger: n objects fewer for one trigger more.
    int saved = 0, triggers = 0, zooms = 0;
    std::set<size_t> used;
    for (int f = 0; f < frames; f++) {
        int next = (f + 1) % frames;
        std::vector<size_t> ends, begins;
        for (size_t n = 0; n < r.rects.size(); n++) {
            auto const& set = r.sets[r.rects[n].set];
            // Only those with a single stretch of time can be replaced as a whole.
            int changes = 0;
            for (int g = 0; g < frames; g++) changes += (set[g] != 0) != (set[(g + 1) % frames] != 0);
            if (changes != 2) continue;
            if (set[f] && !set[next]) ends.push_back(n);
            if (!set[f] && set[next]) begins.push_back(n);
        }
        // Scaling and place, in fine steps: factor x, factor y, and where the point 0, 0 goes.
        std::map<std::tuple<int, int, int, int>, std::vector<std::pair<size_t, size_t>>> same;
        for (size_t a : ends) {
            for (size_t b : begins) {
                auto const &p = r.rects[a], &q = r.rects[b];
                if (p.color != q.color) continue;
                double sx = static_cast<double>(q.w) / p.w, sy = static_cast<double>(q.h) / p.h;
                if (sx < .5 || sx > 2 || sy < .5 || sy > 2) continue;
                same[{static_cast<int>(std::lround(sx * 100)), static_cast<int>(std::lround(sy * 100)), static_cast<int>(std::lround(q.x - p.x * sx)), static_cast<int>(std::lround(q.y - p.y * sy))}].push_back({a, b});
            }
        }
        std::vector<std::pair<size_t, decltype(same)::key_type>> order;
        for (auto const& [key, pairs] : same) order.push_back({pairs.size(), key});
        std::sort(order.rbegin(), order.rend());
        for (auto const& [count, key] : order) {
            if (count < 3) break;
            std::vector<size_t> fresh;
            std::set<size_t> from;
            for (auto [a, b] : same[key]) {
                if (used.count(b) || from.count(a)) continue;
                from.insert(a), fresh.push_back(b);
            }
            // One trigger to scale, and one more to set everything back when the movie starts over.
            if (fresh.size() < 3) continue;
            saved += static_cast<int>(fresh.size()), triggers += 2;
            zooms += std::get<0>(key) != 100 || std::get<1>(key) != 100;
            for (size_t b : fresh) used.insert(b);
        }
    }

    double changed = 0, moved = 0, scaled = 0;
    constexpr int kBlock = 32, kReach = 5;
    for (int f = 0; f < frames; f++) {
        auto const &a = r.pictures[f], &b = r.pictures[(f + 1) % frames];
        for (int y1 = 0; y1 < h; y1 += kBlock) {
            for (int x1 = 0; x1 < w; x1 += kBlock) {
                int x2 = std::min(w, x1 + kBlock), y2 = std::min(h, y1 + kBlock);
                auto wrong = [&](double s, int dx, int dy) {
                    int n = 0;
                    double cx = (x1 + x2) / 2., cy = (y1 + y2) / 2.;
                    for (int y = y1; y < y2; y++) {
                        int from = static_cast<int>(std::floor((y + .5 - cy) / s + cy)) - dy;
                        for (int x = x1; x < x2; x++) {
                            int fx = static_cast<int>(std::floor((x + .5 - cx) / s + cx)) - dx;
                            n += fx < 0 || from < 0 || fx >= w || from >= h || a[from * w + fx] != b[y * w + x];
                        }
                    }
                    return n;
                };
                int still = wrong(1, 0, 0);
                if (!still) continue;
                int shift = still, zoom = still;
                for (int dy = -kReach; dy <= kReach; dy++) {
                    for (int dx = -kReach; dx <= kReach; dx++) shift = std::min(shift, wrong(1, dx, dy));
                }
                zoom = shift;
                for (double s : {.88, .94, 1.06, 1.12}) {
                    for (int dy = -kReach; dy <= kReach; dy++) {
                        for (int dx = -kReach; dx <= kReach; dx++) zoom = std::min(zoom, wrong(s, dx, dy));
                    }
                }
                changed += still, moved += shift, scaled += zoom;
            }
        }
    }
    int const total = static_cast<int>(r.rects.size()) + r.triggers;
    std::printf("%dx%d, %d frames, total %d | shared scaling could save %d for %d triggers (%.1f%%), %d of them real zooms | of what changes, moving explains %.1f%%, zooming %.1f%% more\n", w, h, frames, total,
        saved, triggers, (saved - triggers) * 100. / total, zooms, changed ? (changed - moved) * 100 / changed : 0., changed ? (moved - scaled) * 100 / changed : 0.);
}
