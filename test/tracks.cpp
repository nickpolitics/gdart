// tracks <art 0/1> <quality or level> <file>
// With shared hiding groups, objects that move together only pay for their moves. Looks for such paths: objects of the
// same size and color that are there at different times become one if a path takes it from place to place.
#include "../src/Converter.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

using Offset = std::pair<int, int>;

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
    auto const started = std::chrono::steady_clock::now();
    auto late = [&] { return std::chrono::steady_clock::now() - started > std::chrono::seconds(35); };
    int const frames = static_cast<int>(r.pictures.size()), now = static_cast<int>(r.rects.size()) + r.triggers;
    std::vector<std::vector<int>> when(r.sets.size());
    for (size_t s = 0; s < when.size(); s++) {
        for (int f = 0; f < frames; f++) {
            if (r.sets[s][f]) when[s].push_back(f);
        }
    }
    std::vector<pix::Rect> left;
    for (auto const& x : r.rects) {
        if (x.set) left.push_back(x);
    }
    // Objects that fit a path, sorted by where they are on it. Those in one place at different times become one.
    auto follow = [&](std::vector<Offset> const& path, std::vector<char>* used) {
        std::unordered_map<uint64_t, std::vector<int>> places;
        for (int n = 0; n < static_cast<int>(left.size()); n++) {
            auto const& x = left[n];
            auto const& times = when[x.set];
            auto at = path[times[0]];
            if (!std::all_of(times.begin(), times.end(), [&](int f) { return path[f] == at; })) continue;
            uint64_t key = x.color;
            for (int v : {x.w, x.h, x.x - at.first + 512, x.y - at.second + 512}) key = key << 11 | v;
            places[key].push_back(n);
        }
        int saved = 0;
        for (auto const& [key, list] : places) {
            if (list.size() < 2) continue;
            std::vector<std::vector<char>> objects;
            for (int n : list) {
                auto const& seen = r.sets[left[n].set];
                bool found = false;
                for (auto& busy : objects) {
                    bool free = true;
                    for (int f = 0; f < frames && free; f++) free = !(busy[f] && seen[f]);
                    if (!free) continue;
                    for (int f = 0; f < frames; f++) busy[f] |= seen[f];
                    saved++, found = true;
                    if (used) (*used)[n] = 1;
                    break;
                }
                if (!found) objects.push_back(seen);
            }
        }
        return saved;
    };
    auto movesOf = [&](std::vector<Offset> const& path) {
        int n = 0;
        for (int f = 0; f < frames; f++) n += path[f] != path[(f + 1) % frames];
        return n;
    };
    int total = 0, paths = 0, moves = 0;
    while (!late()) {
        // How often each shift would work between objects of different times.
        std::map<Offset, int> votes;
        std::map<std::tuple<int, int, int>, std::vector<int>> kinds;
        for (int n = 0; n < static_cast<int>(left.size()); n++) kinds[{left[n].color, left[n].w, left[n].h}].push_back(n);
        for (auto const& [kind, list] : kinds) {
            if (list.size() > 300) continue;
            for (int a : list) {
                for (int b : list) {
                    int dx = left[b].x - left[a].x, dy = left[b].y - left[a].y;
                    if (left[a].set != left[b].set && std::abs(dx) < 24 && std::abs(dy) < 24) votes[{dx, dy}]++;
                }
            }
        }
        std::vector<std::pair<int, Offset>> shifts;
        for (auto [d, n] : votes) shifts.push_back({n, d});
        std::sort(shifts.begin(), shifts.end(), std::greater<>());
        shifts.resize(std::min<size_t>(shifts.size(), 14));
        std::vector<Offset> path(frames);
        int best = 0;
        for (bool better = true; better && !late();) {
            better = false;
            std::vector<Offset> next;
            for (int a = 0; a < frames; a++) {
                for (int b = a; b < frames && !late(); b++) {
                    for (auto const& [n, d] : shifts) {
                        auto one = path;
                        for (int f = a; f <= b; f++) one[f] = d;
                        if (int value = follow(one, nullptr) - movesOf(one); value > best) best = value, next = std::move(one), better = true;
                    }
                }
            }
            if (better) path = next;
        }
        if (best <= 0) break;
        std::vector<char> used(left.size());
        follow(path, &used);
        total += best, paths++, moves += movesOf(path);
        std::vector<pix::Rect> rest;
        for (size_t n = 0; n < left.size(); n++) {
            if (!used[n]) rest.push_back(left[n]);
        }
        left = std::move(rest);
    }
    std::printf("now %d | %d paths with %d moves save %d more (%.1f%%)%s\n", now, paths, moves, total, total * 100. / now, late() ? ", stopped early" : "");
}
