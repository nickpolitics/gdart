// triggers <file or "slide:file"> <art 0/1> <quality or level>
// Converts an animation like gdart does, then works out how many objects move and color triggers could save on top of
// the toggles it already uses. Every trigger that would be needed is counted as an object, because the game does too.
// "slide:file" lets a still picture slide over a plain background: the best case for move triggers.
#include "../src/Converter.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>
#include <vector>

struct Box {
    int x, y, w, h, color, layer;
};

// Objects that share their groups: when they are visible and where they are then, compared to where they were placed.
struct Cluster {
    std::vector<Box> boxes;
    std::vector<char> visible;
    std::vector<std::pair<int, int>> at;
    bool always = false;  // needs no toggles
};

int toggles(std::vector<char> const& v) {
    int n = !v[0];
    for (size_t f = 0; f < v.size(); f++) n += v[f] != v[(f + 1) % v.size()];
    return n;
}

// One trigger each time it has to be somewhere else than when it was last seen, the way back to the start included.
int moves(std::vector<char> const& v, std::vector<std::pair<int, int>> const& at) {
    std::vector<std::pair<int, int>> seen;
    for (size_t f = 0; f < v.size(); f++) {
        if (v[f]) seen.push_back(at[f]);
    }
    int n = 0;
    for (size_t i = 0; i < seen.size(); i++) n += seen[i] != seen[(i + 1) % seen.size()];
    return n;
}

int cost(Cluster const& c) {
    return c.boxes.empty() ? 0 : static_cast<int>(c.boxes.size()) + (c.always ? 0 : toggles(c.visible)) + moves(c.visible, c.at);
}

// The best way to let the objects of `a` also do the work of some in `b`. Returns what it saves.
int join(Cluster const& a, Cluster const& b, Cluster* both = nullptr, Cluster* restA = nullptr, Cluster* restB = nullptr) {
    size_t const frames = a.visible.size();
    for (size_t f = 0; f < frames; f++) {
        if (a.visible[f] && b.visible[f]) return 0;
    }
    using Kind = std::tuple<int, int, int, int>;
    std::map<Kind, std::vector<int>> kinds;
    for (int n = 0; n < static_cast<int>(a.boxes.size()); n++) kinds[{a.boxes[n].color, a.boxes[n].layer, a.boxes[n].w, a.boxes[n].h}].push_back(n);
    std::map<std::pair<int, int>, int> votes;
    for (auto const& q : b.boxes) {
        auto it = kinds.find({q.color, q.layer, q.w, q.h});
        if (it == kinds.end() || it->second.size() > 400) continue;
        for (int n : it->second) votes[{q.x - a.boxes[n].x, q.y - a.boxes[n].y}]++;
    }
    if (votes.empty()) return 0;
    std::vector<std::pair<int, std::pair<int, int>>> best;
    for (auto [d, n] : votes) best.push_back({n, d});
    std::partial_sort(best.begin(), best.begin() + std::min<size_t>(3, best.size()), best.end(), std::greater<>());
    int most = 0, before = cost(a) + cost(b);
    for (size_t k = 0; k < std::min<size_t>(3, best.size()); k++) {
        auto d = best[k].second;
        Cluster c{{}, a.visible, a.at}, left{{}, a.visible, a.at, a.always}, right{{}, b.visible, b.at, b.always};
        for (size_t f = 0; f < frames; f++) {
            if (b.visible[f]) c.visible[f] = 1, c.at[f] = {b.at[f].first + d.first, b.at[f].second + d.second};
        }
        std::vector<char> used(a.boxes.size());
        for (auto const& q : b.boxes) {
            auto it = kinds.find({q.color, q.layer, q.w, q.h});
            bool found = false;
            if (it != kinds.end()) {
                for (int n : it->second) {
                    if (used[n] || a.boxes[n].x + d.first != q.x || a.boxes[n].y + d.second != q.y) continue;
                    used[n] = found = true;
                    c.boxes.push_back(a.boxes[n]);
                    break;
                }
            }
            if (!found) right.boxes.push_back(q);
        }
        for (size_t n = 0; n < used.size(); n++) {
            if (!used[n]) left.boxes.push_back(a.boxes[n]);
        }
        c.always = std::all_of(c.visible.begin(), c.visible.end(), [](char v) { return v; });
        int saved = before - cost(c) - cost(left) - cost(right);
        if (saved <= most) continue;
        most = saved;
        if (both) *both = std::move(c), *restA = std::move(left), *restB = std::move(right);
    }
    return most;
}

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::string name = argv[1], error;
    bool slide = name.rfind("slide:", 0) == 0;
    if (slide) name = name.substr(6);
    auto source = pix::load(std::wstring(name.begin(), name.end()), error);
    if (!error.empty()) return std::printf("%s\n", error.c_str()), 1;
    if (slide) {
        auto still = source.frames[0];
        source = {};
        int const count = 16, step = std::max(1, still.width / 12);
        for (int f = 0; f < count; f++) {
            pix::Image image{still.width + step * count, still.height, {}};
            image.rgba.resize(static_cast<size_t>(image.width) * image.height * 4);
            for (int i = 0; i < image.width * image.height; i++) {
                int x = i % image.width - f * step, y = i / image.width;
                uint8_t plain[4] = {120, 190, 250, 255};
                auto from = x >= 0 && x < still.width ? &still.rgba[(static_cast<size_t>(y) * still.width + x) * 4] : plain;
                std::copy_n(from[3] >= 128 ? from : plain, 4, &image.rgba[i * 4ull]);
            }
            source.frames.push_back(image), source.delays.push_back(60);
        }
    }
    pix::Options options;
    options.pixelArt = std::atoi(argv[2]) != 0;
    if (options.pixelArt) options.quality = static_cast<float>(std::atof(argv[3]));
    if (options.pixelArt && slide) options.pixelSize = 1;
    else if (!options.pixelArt) options.autoLevel = static_cast<float>(std::atof(argv[3]));
    auto r = pix::convert(source, options);
    if (!r.error.empty()) return std::printf("%s\n", r.error.c_str()), 1;
    int const frames = static_cast<int>(r.pictures.size()), now = static_cast<int>(r.rects.size()) + r.triggers;

    std::vector<Cluster> all(r.sets.size());
    for (size_t s = 0; s < all.size(); s++) all[s] = {{}, r.sets[s], std::vector<std::pair<int, int>>(frames), s == 0};
    for (auto const& x : r.rects) all[x.set].boxes.push_back({x.x, x.y, x.w, x.h, x.color, x.layer});

    // Colors: objects of the same shape and place that are there at different times. Hopeful, as it ignores which one is on
    // top. Each group of them needs a channel, a color trigger per change, and toggles where the times do not fill the loop.
    int recolored = 0;
    std::map<std::pair<std::pair<int, int>, std::pair<int, int>>, int> pairs;
    std::map<std::tuple<int, int, int, int>, std::vector<std::pair<int, int>>> places;
    for (auto const& x : r.rects) {
        if (x.set) places[{x.x, x.y, x.w, x.h}].push_back({x.set, x.color});
    }
    for (auto& [place, list] : places) {
        std::sort(list.begin(), list.end());
        for (size_t i = 0; i < list.size(); i++) {
            for (size_t j = i + 1; j < list.size(); j++) {
                bool apart = list[i].second != list[j].second;
                for (int f = 0; f < frames && apart; f++) apart = !(r.sets[list[i].first][f] && r.sets[list[j].first][f]);
                if (apart) pairs[{list[i], list[j]}]++;
            }
        }
    }
    for (auto const& [key, n] : pairs) {
        std::vector<char> v(frames);
        std::vector<std::pair<int, int>> color(frames);
        for (int f = 0; f < frames; f++) v[f] = r.sets[key.first.first][f] || r.sets[key.second.first][f], color[f] = {r.sets[key.second.first][f], 0};
        bool full = std::all_of(v.begin(), v.end(), [](char c) { return c; });
        recolored += std::max(0, n - (full ? 0 : toggles(v)) - moves(v, color));
    }

    // Moves: the best pair first, again and again.
    std::map<std::pair<int, int>, int> worth;
    auto rate = [&](int a, int b) {
        if (int saved = join(all[a], all[b]); saved > 0) worth[{a, b}] = saved;
        else worth.erase({a, b});
    };
    for (int a = 1; a < static_cast<int>(all.size()); a++) {
        for (int b = a + 1; b < static_cast<int>(all.size()); b++) rate(a, b);
    }
    int moved = 0, joined = 0;
    while (!worth.empty() && joined < 400) {
        auto best = std::max_element(worth.begin(), worth.end(), [](auto const& a, auto const& b) { return a.second < b.second; });
        auto [a, b] = best->first;
        Cluster both, left, right;
        moved += join(all[a], all[b], &both, &left, &right), joined++;
        all[a] = std::move(left), all[b] = std::move(right);
        all.push_back(std::move(both));
        int c = static_cast<int>(all.size()) - 1;
        for (int n = 1; n <= c; n++) {
            if (n != a) rate(std::min(n, a), std::max(n, a));
            if (n != b && n != a) rate(std::min(n, b), std::max(n, b));
            if (n != a && n != b && n != c) rate(n, c);
        }
    }
    std::printf("%dx%d, %d frames, %zu sets | now %d (%zu objects, %d triggers) | moving saves %d (%.1f%%) in %d steps | recoloring saves at most %d (%.1f%%)\n", r.width, r.height, frames, r.sets.size(),
        now, r.rects.size(), r.triggers, moved, moved * 100. / now, joined, recolored, recolored * 100. / now);
}
