// pixtest <image> <detail> <colors> <max objects> <remove background 0/1, 2 with gaps, 3 automatic> <out.bmp> [simplify] [auto level] [max frames]
// Converts like the mod does, checks that the objects redraw every frame exactly, and saves up to 6 frames side by side.
#include "../src/Converter.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>

// OKLab, as the converter uses it.
std::array<double, 3> lab(double red, double green, double blue) {
    auto light = [](double c) { return c /= 255, c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4); };
    double r = light(red), g = light(green), b = light(blue);
    double l = std::cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b), m = std::cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b), s = std::cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
    return {.2104542553 * l + .793617785 * m - .0040720468 * s, 1.9779984951 * l - 2.428592205 * m + .4505937099 * s, .0259040371 * l + .7827717662 * m - .808675766 * s};
}

// How true the colors are over the whole length: the usual difference, whether all of it got darker or paler,
// and how much of the original has a color that the palette has nothing close to.
void checkColors(pix::Animation const& source, pix::Result const& r) {
    double difference = 0, light = 0, vivid = 0, vividBefore = 0, lost = 0, count = 0, zone[3][4] = {};  // darks, middle, lights: difference, lighter, vivid, count
    std::vector<std::array<double, 3>> tones;
    for (auto c : r.palette) tones.push_back(lab(c.r, c.g, c.b));
    int total = std::max(1, std::accumulate(source.delays.begin(), source.delays.end(), 0)), samples = source.frames.size() > 1 ? 30 : 1;
    auto at = [](std::vector<int> const& delays, int time) {
        size_t f = 0;
        for (; f + 1 < delays.size() && time >= delays[f]; f++) time -= delays[f];
        return f;
    };
    for (int n = 0; n < samples; n++) {
        int time = static_cast<int>((n + .5) * total / samples);
        auto const& image = source.frames[at(source.delays, time)];
        auto const& picture = r.pictures[at(r.delays, time)];
        if (std::abs(static_cast<double>(image.width) / image.height - static_cast<double>(r.width) / r.height) > .05) return void(std::printf(" | colors not compared (cropped)"));
        for (int y = 0; y < image.height; y += 2) {
            for (int x = 0; x < image.width; x += 2) {
                auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                int now = picture[y * r.height / image.height * r.width + x * r.width / image.width];
                if (p[3] < 128 || now < 0) continue;
                auto want = lab(p[0], p[1], p[2]), have = tones[now];
                auto apart = [&](std::array<double, 3> const& c) { return std::hypot(c[0] - want[0], c[1] - want[1], c[2] - want[2]); };
                auto& z = zone[want[0] < .4 ? 0 : want[0] < .8 ? 1 : 2];
                z[0] += apart(have), z[1] += have[0] - want[0], z[2] += std::hypot(have[1], have[2]) - std::hypot(want[1], want[2]), z[3]++;
                double least = 9;
                for (auto const& t : tones) least = std::min(least, apart(t));
                difference += apart(have), light += have[0] - want[0], vivid += std::hypot(have[1], have[2]), vividBefore += std::hypot(want[1], want[2]), lost += least > .06, count++;
            }
        }
    }
    auto show = [&](char const* name, double const* z) {
        if (z[3] > count * .005) std::printf(", %s %.4f/%+.4f/%+.4f", name, z[0] / z[3], z[1] / z[3], z[2] / z[3]);
    };
    std::printf(" | COLORS off %.4f, lighter %+.4f, vivid %.1f%%, lost %.2f%%", difference / count, light / count, vividBefore > count * .001 ? vivid * 100 / vividBefore : 100., lost * 100 / count);
    show("darks", zone[0]), show("middle", zone[1]), show("lights", zone[2]);
}

// Every pixel of the file in every frame, against what the objects show at that moment.
void checkFrames(pix::Animation const& source, pix::Result const& r, pix::Grid grid) {
    int x1 = 1 << 30, y1 = 1 << 30, x2 = 0, y2 = 0;  // empty borders are cut off
    for (auto const& image : source.frames) {
        for (int i = 0; i < image.width * image.height; i++) {
            if (image.rgba[i * 4 + 3] < 128) continue;
            int x = i % image.width, y = i / image.width;
            x1 = std::min(x1, x), y1 = std::min(y1, y), x2 = std::max(x2, x + 1), y2 = std::max(y2, y + 1);
        }
    }
    std::vector<std::array<double, 3>> tones;
    for (auto c : r.palette) tones.push_back(lab(c.r, c.g, c.b));
    double same = 0, seen = 0, count = 0, worst = 0, sum = 0, plain = 0, far = 0;
    int time = 0, whole = 0;
    std::string list;
    for (size_t f = 0; f < source.frames.size(); f++) {
        int now = time + source.delays[f] / 2;
        size_t n = 0;
        for (; n + 1 < r.delays.size() && now >= r.delays[n]; n++) now -= r.delays[n];
        time += source.delays[f];
        auto const& image = source.frames[f];
        double wrong = 0, all = 0, equal = 0;
        for (int y = y1; y < y2; y++) {
            for (int x = x1; x < x2; x++) {
                auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                int cx = (x - x1) * r.width / (x2 - x1), cy = (y - y1) * r.height / (y2 - y1);
                if (grid.size > 0) {
                    // Pixel art: only the middle of each drawn pixel, as its edges may be blurred in the file.
                    float gx = (x + .5f - grid.x) / grid.size, gy = (y + .5f - grid.y) / grid.size;
                    if (std::abs(gx - std::floor(gx) - .5f) > .5f / grid.size + .1f || std::abs(gy - std::floor(gy) - .5f) > .5f / grid.size + .1f) continue;
                    cx = static_cast<int>(std::floor(gx) - std::floor((x1 + .5f - grid.x) / grid.size)), cy = static_cast<int>(std::floor(gy) - std::floor((y1 + .5f - grid.y) / grid.size));
                    if (cx < 0 || cy < 0 || cx >= r.width || cy >= r.height) continue;
                }
                int c = r.pictures[n][cy * r.width + cx];
                bool there = p[3] >= 128;
                if (!there && c < 0) continue;
                all++;
                if (there != (c >= 0)) { wrong++, sum += .5; continue; }
                auto const& have = r.palette[c];
                equal += std::max({std::abs(have.r - p[0]), std::abs(have.g - p[1]), std::abs(have.b - p[2])}) <= 4;
                int const channel = std::max({std::abs(have.r - p[0]), std::abs(have.g - p[1]), std::abs(have.b - p[2])});
                plain += channel, far += channel > 16;
                auto want = lab(p[0], p[1], p[2]);
                double off = std::hypot(tones[c][0] - want[0], tones[c][1] - want[1], tones[c][2] - want[2]);
                sum += off, wrong += off > .05;
            }
        }
        double least = 1e9;
        size_t fits = 0;
        for (size_t m = 0; m < r.pictures.size() && grid.size <= 0; m++) {
            double off = 0;
            for (int y = y1; y < y2; y += 3) {
                for (int x = x1; x < x2; x += 3) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                    int c = r.pictures[m][(y - y1) * r.height / (y2 - y1) * r.width + (x - x1) * r.width / (x2 - x1)];
                    if (p[3] < 128 || c < 0) { off += (p[3] >= 128) != (c >= 0); continue; }
                    auto want = lab(p[0], p[1], p[2]);
                    off += std::hypot(tones[c][0] - want[0], tones[c][1] - want[1], tones[c][2] - want[2]) > .05;
                }
            }
            if (off < least) least = off, fits = m;
        }
        list += " " + std::to_string(n) + "/" + std::to_string(static_cast<int>(wrong * 100 / std::max(1., all))) + "/" + std::to_string(fits) + "/" + std::to_string(static_cast<int>(least * 900 / std::max(1., all)));
        same += equal, seen += wrong, count += all, worst = std::max(worst, wrong * 100 / std::max(1., all)), whole += equal == all;
    }
    std::printf(" | PER FRAME (shown, wrong %%, best fit, wrong %%):%s", list.c_str());
    std::printf("\nFRAMES %zu: right color %.2f%%, visibly wrong %.2f%% (worst frame %.2f%%), off by %.4f, RGB off by %.2f of 255 and more than 16 for %.2f%%, perfect frames %d\n", source.frames.size(), same * 100 / count, seen * 100 / count, worst, sum / count, plain / count, far * 100 / count, whole);
}

// Places that stay the same in the file from one frame to the next, but not in the result.
void checkFlicker(pix::Animation const& source, pix::Result const& r) {
    int x1 = 1 << 30, y1 = 1 << 30, x2 = 0, y2 = 0;
    for (auto const& image : source.frames) {
        for (int i = 0; i < image.width * image.height; i++) {
            if (image.rgba[i * 4ull + 3] < 128) continue;
            x1 = std::min(x1, i % image.width), y1 = std::min(y1, i / image.width), x2 = std::max(x2, i % image.width + 1), y2 = std::max(y2, i / image.width + 1);
        }
    }
    auto shownAt = [&](int time) {
        size_t n = 0;
        for (; n + 1 < r.delays.size() && time >= r.delays[n]; n++) time -= r.delays[n];
        return n;
    };
    int const W = r.width, H = r.height, frames = static_cast<int>(source.frames.size());
    auto want = [&](int f, int x, int y) {
        auto const& image = source.frames[f];
        std::array<int, 4> c{};
        int const sx = std::min(x2 - 1, x1 + (2 * x + 1) * (x2 - x1) / (2 * W)), sy = std::min(y2 - 1, y1 + (2 * y + 1) * (y2 - y1) / (2 * H));
        for (int q = 0; q < 4; q++) c[q] = image.rgba[(static_cast<size_t>(sy) * image.width + sx) * 4 + q];
        if (c[3] < 128) c = {};
        return c;
    };
    auto have = [&](size_t n, int x, int y) {
        std::array<int, 4> c{};
        if (!r.shown.empty() && !r.shapes.empty()) {
            auto p = &r.shown[n][(static_cast<size_t>((2 * y + 1) * r.shownHeight / (2 * H)) * r.shownWidth + (2 * x + 1) * r.shownWidth / (2 * W)) * 4];
            for (int q = 0; q < 4; q++) c[q] = p[q];
        }
        else if (int k = r.pictures[n][y * W + x]; k >= 0) c = {r.palette[k].r, r.palette[k].g, r.palette[k].b, 255};
        return c;
    };
    auto far = [](auto const& a, auto const& b) { int out = 0; for (int q = 0; q < 4; q++) out = std::max(out, std::abs(a[q] - b[q])); return out; };
    std::vector<int> times(W * H);
    double events = 0, all = 0;
    int time = 0;
    std::vector<size_t> at;
    for (int f = 0; f < frames; f++) at.push_back(shownAt(time + source.delays[f] / 2)), time += source.delays[f];
    for (int f = 0; f < frames; f++) {
        int const g = (f + 1) % frames;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            if (far(want(f, x, y), want(g, x, y)) > 3) continue;
            all++;
            if (far(have(at[f], x, y), have(at[g], x, y)) > 14) events++, times[y * W + x]++;
        }
    }
    std::printf("\nFLICKER %.3f%% of what holds still, %.0f times", events * 100 / std::max(1., all), events);
    if (!std::getenv("PIXTEST_SPOTS")) return void(std::printf("\n"));
    std::printf(", size %dx%d\n", W, H);
    std::vector<int> order(W * H);
    for (int i = 0; i < W * H; i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return times[a] > times[b]; });
    for (int n = 0; n < 14 && times[order[n]]; n++) {
        int const x = order[n] % W, y = order[n] / W;
        std::printf("%d,%d x%d:", x, y, times[order[n]]);
        for (int f = 0; f < std::min(frames, 12); f++) { auto a = want(f, x, y), b = have(at[f], x, y); std::printf(" %02x%02x%02x>%02x%02x%02x", a[0], a[1], a[2], b[0], b[1], b[2]); }
        std::printf("\n");
    }
}

static uint64_t fingerprint(pix::Result const& r) {
    uint64_t hash = 14695981039346656037ull;
    auto add = [&](auto value) {
        unsigned char bytes[sizeof(value)];
        std::memcpy(bytes, &value, sizeof(value));
        for (unsigned char b : bytes) hash = (hash ^ b) * 1099511628211ull;
    };
    auto all = [&](auto const& list) {
        add(list.size());
        for (auto v : list) add(v);
    };
    add(r.width), add(r.height), add(r.triggers), add(r.opaque), add(r.detail), add(r.colors), add(r.simplify), add(r.shades), add(r.blocks);
    add(r.difference), add(r.shapesBefore), add(r.shapesAfter), add(r.shownWidth), add(r.shownHeight);
    all(r.palette), all(r.tones), all(r.pixels), all(r.delays);
    for (auto const& v : r.pictures) all(v);
    for (auto const& v : r.sets) all(v);
    for (auto const& v : r.hiders) all(v);
    for (auto const& v : r.hidersOf) all(v);
    for (auto const& v : r.shown) all(v);
    for (auto const& x : r.rects) {
        add(x.x), add(x.y), add(x.w), add(x.h), add(x.color), add(x.layer), add(x.set), add(static_cast<char>(x.turned));
        for (float g : x.grow) add(g);
    }
    for (auto const& s : r.shapes) add(s.kind), add(s.x), add(s.y), add(s.w), add(s.h), add(s.turn), add(s.tone), add(s.layer), add(s.set);
    return hash;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 7) return 2;
    std::string error;
    auto opened = std::chrono::steady_clock::now();
    auto source = pix::load(argv[1], error);
    auto reading = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - opened).count();
    if (!error.empty()) return std::printf("LOAD FAILED: %s\n", error.c_str()), 1;
    if (std::getenv("PIXTEST_GRID")) {
        // Average colors of 4 x 4 fields, to compare with what a browser shows at the same time.
        for (int time : {0, 1000}) {
            int f = 0, t = 0;
            while (f + 1 < static_cast<int>(source.frames.size()) && t + source.delays[f] <= time) t += source.delays[f++];
            auto const& image = source.frames[f];
            for (int n = 0; n < 16; n++) {
                double sum[3] = {}, count = 0;
                for (int y = image.height * (n / 4) / 4; y < image.height * (n / 4 + 1) / 4; y++) {
                    for (int x = image.width * (n % 4) / 4; x < image.width * (n % 4 + 1) / 4; x++, count++) {
                        for (int c = 0; c < 3; c++) sum[c] += image.rgba[(static_cast<size_t>(y) * image.width + x) * 4 + c];
                    }
                }
                std::printf("%.1f %.1f %.1f ", sum[0] / count, sum[1] / count, sum[2] / count);
            }
        }
        return 0;
    }
    pix::Options options;
    options.detail = _wtoi(argv[2]), options.colors = _wtoi(argv[3]), options.maxObjects = _wtoi(argv[4]), options.removeBackground = _wtoi(argv[5]) != 0, options.clearGaps = _wtoi(argv[5]) == 2;
    if (_wtoi(argv[5]) == 3) options.removeBackground = pix::flatBackground(source), options.clearGaps = pix::gapsInside(source);  // like the mod
    options.simplify = argc > 7 ? _wtoi(argv[7]) : 0, options.autoLevel = argc > 8 ? static_cast<float>(_wtof(argv[8])) : 0;
    if (options.autoLevel == 0) options.autoLevel = pix::kManual;
    if (std::getenv("PIXTEST_STRAIGHT")) options.slopes = false;
    // PIXTEST_ART: pixel art. auto, or the size of its pixels. PIXTEST_PART: x,y,w,h, or n for the nth sprite.
    if (char const* art = std::getenv("PIXTEST_ART")) {
        auto t = std::chrono::steady_clock::now();
        auto grid = pix::findGrid(source);
        auto sprites = pix::findSprites(source, grid);
        std::printf("grid %.3f at %.2f, %.2f, %zu sprites, %lld ms | ", grid.size, grid.x, grid.y, sprites.size(), static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count()));
        if (!std::strcmp(art, "find")) return std::printf("\n"), 0;
        if (_wtoi(argv[5]) == 3) options.clearGaps = pix::gapsInArt(source);
        if (char const* quality = std::getenv("PIXTEST_QUALITY")) options.quality = static_cast<float>(std::atof(quality));
        options.pixelArt = true, options.pixelSize = static_cast<float>(std::atof(art));
        if (char const* part = std::getenv("PIXTEST_PART")) {
            auto& p = options.part;
            if (std::sscanf(part, "%d,%d,%d,%d", &p.x, &p.y, &p.w, &p.h) != 4) p = sprites.at(std::atoi(part));
        }
    }
    if (char const* save = std::getenv("PIXTEST_RAW")) {
        std::ofstream(save, std::ios::binary).write(reinterpret_cast<char const*>(source.frames[0].rgba.data()), static_cast<std::streamsize>(source.frames[0].rgba.size()));
        return std::printf("%dx%d\n", source.frames[0].width, source.frames[0].height), 0;
    }
    // PIXTEST_PLACED=1.3: as if the game needed 1.3 times as many objects, to see that the limit still holds.
    if (char const* more = std::getenv("PIXTEST_PLACED")) {
        options.placed = [by = std::atof(more)](pix::Result const& r) { return static_cast<int>(std::ceil((r.shapes.empty() ? r.rects.size() : r.shapes.size()) * by)) + r.triggers; };
    }
    std::printf("read in %lld ms | ", static_cast<long long>(reading));
    if (argc > 9) options.maxFrames = _wtoi(argv[9]);
    auto start = std::chrono::steady_clock::now();
    // With PIXTEST_STOP set, the work is stopped again and again at different moments, as when settings change.
    if (std::getenv("PIXTEST_STOP")) {
        double worst = 0;
        for (int n = 0; n < 25; n++) {
            std::atomic<float> bar = 0;
            pix::Result stopped;
            std::thread work([&] { stopped = pix::convert(source, options, &bar); });
            while (bar < n / 25.f) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            auto asked = std::chrono::steady_clock::now();
            bar = pix::kStop;
            work.join();
            worst = std::max(worst, std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count());
        }
        return std::printf("stopped 25 times, slowest %.2f s\n", worst), 0;
    }
    // Watches the progress the way the window does: seconds at which each tenth of the bar was reached, and the longest pause.
    std::atomic<float> progress = 0;
    std::atomic<bool> done = false;
    std::string marks;
    double pause = 0;
    options.live = std::make_shared<pix::Live>();
    char const* const film = std::getenv("PIXTEST_LIVE");
    std::thread watch([&] {
        int seen = 0, drawn = 0;
        float first = 0;
        auto since = [&](auto from) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
        float last = 0;
        int tenth = 1;
        for (auto moved = std::chrono::steady_clock::now(); !done; std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
            float now = progress;
            pause = std::max(pause, since(moved));
            if (now < last) marks += " BACKWARDS";
            if (now > last + .002f) last = now, moved = std::chrono::steady_clock::now();
            if (film) {
                std::lock_guard hold(options.live->lock);
                float const bar = std::min(1.f, progress.load());
                if (auto const& l = *options.live; l.version != seen || (!l.order.empty() && drawn != static_cast<int>(bar * 100))) {
                    if (l.version != seen) first = bar;
                    seen = l.version, drawn = static_cast<int>(bar * 100);
                    auto const picture = l.part((bar - first) / std::max(.01f, l.until - first));
                    std::ofstream f(film, std::ios::binary | std::ios::app);
                    int head[3] = {l.width, l.height, static_cast<int>(since(start) * 1000)};
                    f.write(reinterpret_cast<char const*>(head), 12), f.write(reinterpret_cast<char const*>(picture.data()), static_cast<std::streamsize>(picture.size()));
                }
            }
            char text[16];
            for (; tenth <= 10 && now >= tenth * .1f - .0001f; tenth++) std::snprintf(text, sizeof(text), " %.1f", since(start)), marks += text;
        }
    });
    auto r = pix::convert(source, options, &progress);
    done = true;
    watch.join();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    if (!r.error.empty()) return std::printf("FAILED: %s\n", r.error.c_str()), 1;
    // PIXTEST_HASH: one number for everything that gets placed or shown, to prove that a change to the code changes no result.
    if (std::getenv("PIXTEST_HASH")) {
        // PIXTEST_TRUE: how far it is from the file as the game draws it, in all frames, in 255ths. With a name it also saves the
        // picture in the middle of the movie next to the original.
        if (char const* name = std::getenv("PIXTEST_TRUE")) {
            // The same part that the converter keeps, in a size that is quick to compare.
            int x1 = 1 << 30, y1 = 1 << 30, x2 = -1, y2 = -1;
            for (auto const& o : source.frames) {
                for (int y = 0; y < o.height; y++) {
                    for (int x = 0; x < o.width; x++) {
                        if (o.rgba[(static_cast<size_t>(y) * o.width + x) * 4 + 3] >= 128) x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                    }
                }
            }
            double sum = 0, count = 0;
            size_t const middle = r.pictures.size() / 2;
            int time = 0, from = 0;
            size_t at = 0;
            for (size_t f = 0; f < r.pictures.size(); time += r.delays[f++]) {
                while (at + 1 < source.frames.size() && from + source.delays[at] <= time) from += source.delays[at++];
                auto const& whole = source.frames[at];
                pix::Image o{x2 - x1 + 1, y2 - y1 + 1, {}};
                for (int y = y1; y <= y2; y++) {
                    auto row = whole.rgba.begin() + (static_cast<ptrdiff_t>(y) * whole.width + x1) * 4;
                    o.rgba.insert(o.rgba.end(), row, row + static_cast<ptrdiff_t>(o.width) * 4);
                }
                o = pix::shrink(o, 1000);
                constexpr int kFine = 2;  // looks at four places in each pixel
                int const w = o.width * kFine, h = o.height * kFine;
                std::vector<float> seen(static_cast<size_t>(w) * h * 4);  // color and how solid it is
                double const sx = static_cast<double>(w) / r.width, sy = static_cast<double>(h) / r.height;
                if (r.shapes.empty()) {
                    for (int y = 0; y < h; y++) {
                        for (int x = 0; x < w; x++) {
                            int const i = r.pictures[f][static_cast<size_t>((y + .5) / sy) * r.width + static_cast<size_t>((x + .5) / sx)];
                            if (i < 0) continue;
                            auto to = &seen[(static_cast<size_t>(y) * w + x) * 4];
                            to[0] = r.palette[i].r, to[1] = r.palette[i].g, to[2] = r.palette[i].b, to[3] = 1;
                        }
                    }
                }
                for (auto const& s : r.shapes) {
                    if (!r.sets.empty() && !r.sets[s.set][f]) continue;
                    auto const c = pix::colorOf(s.tone);
                    double const turn = s.turn / 180 * 3.14159265358979, cs = std::cos(turn), sn = std::sin(turn), hw = s.w / 2, hh = s.h / 2;
                    double const rx = std::abs(cs) * hw + std::abs(sn) * hh, ry = std::abs(sn) * hw + std::abs(cs) * hh;
                    int const top = std::max(0, static_cast<int>((s.y - ry) * sy)), end = std::min(h - 1, static_cast<int>((s.y + ry) * sy));
                    int const first = std::max(0, static_cast<int>((s.x - rx) * sx)), last = std::min(w - 1, static_cast<int>((s.x + rx) * sx));
                    for (int y = top; y <= end; y++) {
                        for (int x = first; x <= last; x++) {
                            double const dx = (x + .5) / sx - s.x, dy = (y + .5) / sy - s.y, u = (dx * cs + dy * sn) / hw, v = (dy * cs - dx * sn) / hh;
                            if (std::abs(u) >= 1 || std::abs(v) >= 1) continue;
                            float const a = pix::fadeOf(s.kind, static_cast<float>(u + 1) / 2, static_cast<float>(v + 1) / 2);
                            auto to = &seen[(static_cast<size_t>(y) * w + x) * 4];
                            to[0] += (c.r - to[0]) * a, to[1] += (c.g - to[1]) * a, to[2] += (c.b - to[2]) * a, to[3] += (1 - to[3]) * a;
                        }
                    }
                }
                std::vector<uint8_t> file;
                if (f == middle) {
                    file.resize(54 + static_cast<size_t>(o.width) * 2 * o.height * 4);
                    auto put = [&](int to, int value) { std::memcpy(&file[to], &value, 4); };
                    file[0] = 'B', file[1] = 'M', put(2, static_cast<int>(file.size())), put(10, 54), put(14, 40), put(18, o.width * 2), put(22, -o.height), file[26] = 1, file[28] = 32;
                }
                for (int y = 0; y < o.height; y++) {
                    for (int x = 0; x < o.width; x++) {
                        auto p = &o.rgba[(static_cast<size_t>(y) * o.width + x) * 4];
                        float c[3] = {};
                        // Black behind both. Fading ones already are mixed with it.
                        for (int k = 0; k < kFine * kFine; k++) {
                            for (int q = 0; q < 3; q++) c[q] += seen[(static_cast<size_t>(y * kFine + k / kFine) * w + x * kFine + k % kFine) * 4 + q] / (kFine * kFine);
                        }
                        for (int q = 0; q < 3; q++) {
                            float const d = c[q] - static_cast<float>(p[q] * p[3]) / 255;
                            sum += d * d, count++;
                        }
                        if (file.empty()) continue;
                        auto to = &file[54 + (static_cast<size_t>(y) * o.width * 2 + x) * 4];
                        for (int q = 0; q < 3; q++) to[q] = static_cast<uint8_t>(std::clamp(c[2 - q], 0.f, 255.f)), to[o.width * 4 + q] = static_cast<uint8_t>(p[2 - q] * p[3] / 255);
                    }
                }
                if (!file.empty() && std::strlen(name) > 1) std::ofstream(name, std::ios::binary).write(reinterpret_cast<char const*>(file.data()), static_cast<std::streamsize>(file.size()));
            }
            std::printf("true %.2f | ", std::sqrt(sum / std::max(1., count)));
        }        return std::printf("%lld ms | %zu rects, %zu shapes, %d triggers | %dx%d, %zu frames, off by %.5f | bar%s, pause %.1f | hash %016llx\n", static_cast<long long>(ms), r.rects.size(), r.shapes.size(), r.triggers,
            r.width, r.height, r.pictures.size(), r.difference, marks.c_str(), pause, static_cast<unsigned long long>(fingerprint(r))), 0;
    }
    int frames = static_cast<int>(r.pictures.size()), runs = 0;  // runs: what simple importers do, one object per run of equal pixels
    bool exact = r.delays.size() == r.pictures.size();
    for (int f = 0; f < frames; f++) {
        auto const& p = r.pictures[f];
        for (int i = 0; i < static_cast<int>(p.size()); i++) runs += p[i] >= 0 && (i % r.width == 0 || p[i - 1] != p[i]);
        exact &= pix::draw(r, f) == p;
    }
    // The game hides an object while any of its groups is off. That has to give the same times.
    if (frames > 1) {
        for (size_t s = 0; s < r.sets.size(); s++) {
            exact &= r.hidersOf[s].size() <= 8;
            for (int f = 0; f < frames; f++) {
                bool shown = true;
                for (int h : r.hidersOf[s]) shown &= !r.hiders[h][f];
                exact &= shown == static_cast<bool>(r.sets[s][f]);
            }
        }
    }
    int objects = static_cast<int>(r.rects.size());
    if (std::getenv("PIXTEST_STRAIGHT")) r.shapes.clear();
    if (!r.shapes.empty()) {
        int kinds[4] = {}, angled = 0;
        bool good = r.shown.size() == r.pictures.size();
        double out = 0;
        for (auto const& s : r.shapes) {
            kinds[s.kind]++, angled += std::fmod(s.turn, 90.f) != 0;
            good &= s.set == 0 || s.set < static_cast<int>(r.sets.size());
            double a = s.turn / 180 * 3.14159265, x = (std::abs(std::cos(a)) * s.w + std::abs(std::sin(a)) * s.h) / 2, y = (std::abs(std::sin(a)) * s.w + std::abs(std::cos(a)) * s.h) / 2;
            if (s.kind == 0) out = std::max({out, x - s.x, y - s.y, s.x + x - r.width, s.y + y - r.height});
            good &= s.w > 0 && s.h > 0 && std::isfinite(s.x + s.y + s.w + s.h);
        }
        std::printf("SHAPES %zu of %zu %s: off by %.4f -> %.4f, solid %d, fade %d, corner %d, inner %d, angled %d, reach out %.2f px, layers %d", r.shapes.size(), r.rects.size(), good ? "good" : "BAD", r.shapesBefore, r.shapesAfter, kinds[0], kinds[1], kinds[2], kinds[3], angled, out, r.shapes.back().layer + 1);
        // How much is see-through in the middle of the picture, and how much changes from frame to frame.
        double open = 0, change = 0, before = 0, count = 0;
        for (size_t f = 0; f < r.shown.size(); f++) {
            auto const &a = r.shown[f], &b = r.shown[(f + 1) % r.shown.size()];
            auto const &p = r.pictures[f], &q = r.pictures[(f + 1) % r.pictures.size()];
            for (int y = 0; y < r.shownHeight; y += 2) {
                for (int x = 0; x < r.shownWidth; x += 2) {
                    size_t i = (static_cast<size_t>(y) * r.shownWidth + x) * 4;
                    int c = y * r.height / r.shownHeight * r.width + x * r.width / r.shownWidth;
                    open += p[c] >= 0 && a[i + 3] < 230, count++;
                    change += std::abs(a[i] - b[i]) + std::abs(a[i + 1] - b[i + 1]) + std::abs(a[i + 2] - b[i + 2]);
                    if (p[c] >= 0 && q[c] >= 0) before += std::abs(r.palette[p[c]].r - r.palette[q[c]].r) + std::abs(r.palette[p[c]].g - r.palette[q[c]].g) + std::abs(r.palette[p[c]].b - r.palette[q[c]].b);
                }
            }
        }
        // Thin slits: drawn from the placed shapes, far finer than they were made. Something thin that is unlike both of its sides and
        // unlike anything the original has nearby.
        {
            auto o = source.frames[0];
            {
                // Empty borders are cut off, over all frames.
                int x1 = o.width, y1 = o.height, x2 = 0, y2 = 0;
                for (auto const& image : source.frames) {
                    for (int i = 0; i < image.width * image.height; i++) {
                        if (image.rgba[i * 4ull + 3] >= 128) x1 = std::min(x1, i % image.width), y1 = std::min(y1, i / image.width), x2 = std::max(x2, i % image.width + 1), y2 = std::max(y2, i / image.width + 1);
                    }
                }
                pix::Image part{x2 - x1, y2 - y1, {}};
                for (int y = y1; y < y2; y++) part.rgba.insert(part.rgba.end(), o.rgba.begin() + (static_cast<size_t>(y) * o.width + x1) * 4, o.rgba.begin() + (static_cast<size_t>(y) * o.width + x2) * 4);
                o = std::move(part);
            }
            double off = 0;
            int const k = std::max(2, 1400 / std::max(r.width, r.height)), W = r.width * k, H = r.height * k;
            std::vector<std::array<float, 4>> px(static_cast<size_t>(W) * H, {0, 0, 0, 0});
            for (auto const& s : r.shapes) {
                if (!r.sets.empty() && !r.sets[s.set][0]) continue;
                auto tone = pix::colorOf(s.tone);
                float a = s.turn / 180 * 3.14159265f, c = std::cos(a), n = std::sin(a), w = s.w + .06f * std::max(r.width, r.height) / 180, h = s.h + .06f * std::max(r.width, r.height) / 180;
                float rx = (std::abs(c) * w + std::abs(n) * h) / 2, ry = (std::abs(n) * w + std::abs(c) * h) / 2;
                for (int y = std::max(0, static_cast<int>((s.y - ry) * k)); y < std::min<int>(H, static_cast<int>((s.y + ry) * k) + 1); y++) {
                    for (int x = std::max(0, static_cast<int>((s.x - rx) * k)); x < std::min<int>(W, static_cast<int>((s.x + rx) * k) + 1); x++) {
                        float dx = (x + .5f) / k - s.x, dy = (y + .5f) / k - s.y, u = (dx * c + dy * n) / w + .5f, v = (dy * c - dx * n) / h + .5f;
                        if (u < 0 || v < 0 || u > 1 || v > 1) continue;
                        float f = pix::fadeOf(s.kind, u, v);
                        auto& p = px[static_cast<size_t>(y) * W + x];
                        float const rgb[] = {static_cast<float>(tone.r), static_cast<float>(tone.g), static_cast<float>(tone.b), 255.f};
                        for (int q = 0; q < 4; q++) p[q] = p[q] * (1 - f) + rgb[q] * f;
                    }
                }
            }
            double cuts = 0, holes = 0, all = 0;
            std::vector<char> mark(px.size());
            bool const same = std::abs(static_cast<double>(o.width) / o.height - static_cast<double>(r.width) / r.height) < .02;
            int const t = std::max(2, k * 2 / 3), reach = std::max(1, static_cast<int>(std::lround(1.5 * o.width / r.width)));
            for (int y = t; same && y < H - t; y++) {
                for (int x = t; x < W - t; x++) {
                    auto at = [&](int ax, int ay) -> std::array<float, 4> const& { return px[static_cast<size_t>(ay) * W + ax]; };
                    auto far4 = [](auto const& p, auto const& q) { return std::max({std::abs(p[0] - q[0]), std::abs(p[1] - q[1]), std::abs(p[2] - q[2]), std::abs(p[3] - q[3])}); };
                    auto const& p = at(x, y);
                    all++;
                    {
                        auto s = &o.rgba[(static_cast<size_t>(y * o.height / H) * o.width + x * o.width / W) * 4];
                        if (s[3] < 128) off += p[3] * p[3];
                        else for (int q = 0; q < 3; q++) off += (p[q] - s[q]) * (p[q] - s[q]) / 3;
                    }
                    bool thin = false;
                    for (auto [dx, dy] : {std::pair{t, 0}, {0, t}, {t, t}, {t, -t}}) thin |= std::min(far4(p, at(x - dx, y - dy)), far4(p, at(x + dx, y + dy))) > 28;
                    if (!thin) continue;
                    int const sx = x * o.width / W, sy = y * o.height / H;
                    float low[4] = {255, 255, 255, 255}, high[4] = {};
                    for (int yy = std::max(0, sy - reach); yy <= std::min(o.height - 1, sy + reach); yy++) {
                        for (int xx = std::max(0, sx - reach); xx <= std::min(o.width - 1, sx + reach); xx++) {
                            for (int q = 0; q < 4; q++) { float v = o.rgba[(static_cast<size_t>(yy) * o.width + xx) * 4 + q]; low[q] = std::min(low[q], v), high[q] = std::max(high[q], v); }
                        }
                    }
                    if (low[3] < 128 && high[3] >= 128) continue;  // the outline itself
                    float out = 0;
                    for (int q = 0; q < 4; q++) out = std::max({out, low[q] - p[q], p[q] - high[q]});
                    mark[static_cast<size_t>(y) * W + x] = out > 28;
                    cuts += out > 28, holes += low[3] > 128 && p[3] < 200;
                }
            }
            if (char const* save = std::getenv("PIXTEST_CUTS")) {
                std::ofstream f(save, std::ios::binary);
                f.write(reinterpret_cast<char const*>(&W), 4), f.write(reinterpret_cast<char const*>(&H), 4);
                for (int i = 0; i < W * H; i++) { uint8_t b[4]; for (int q = 0; q < 4; q++) b[q == 3 ? 3 : 2 - q] = static_cast<uint8_t>(px[i][q]); f.write(reinterpret_cast<char const*>(b), 4); }
                f.write(mark.data(), static_cast<std::streamsize>(mark.size()));
            }
            std::printf(" | TRUE OFF %.2f, CUTS %.3f%%, see-through %.4f%%", std::sqrt(off / std::max(1., all)), cuts * 100 / std::max(1., all), holes * 100 / std::max(1., all));
        }
        std::printf(", open %.3f%%, change per frame %.2f (rectangles %.2f)\n", open * 100 / count, change / count / 3, before / count / 3);
    }
    if (std::getenv("PIXTEST_RECTS")) {
        for (auto const& x : r.rects) std::printf("RECT %02x%02x%02x %d,%d %dx%d layer %d\n", r.palette[x.color].r, r.palette[x.color].g, r.palette[x.color].b, x.x, x.y, x.w, x.h, x.layer);
        std::printf("light:");
        for (int i = 0; i < static_cast<int>(r.pixels.size()); i++) std::printf("%s%02x", i % r.width ? "" : "\n", r.pixels[i] + 1);
        std::printf("\n");
    }
    bool fits = !options.maxObjects || objects + r.triggers <= options.maxObjects;
    std::printf("%dx%d -> %dx%d | colors %d, simplify %d | runs %d, objects %d | off by %.4f | layers %d | %lld ms | redraw %s | limit %s%s", source.frames[0].width,
        source.frames[0].height, r.width, r.height, r.shades, r.simplify, runs, objects, r.difference, r.rects.back().layer + 1, static_cast<long long>(ms),
        exact ? "exact" : "WRONG", fits ? "ok" : "EXCEEDED", r.reduced ? " (detail lowered)" : "");
    std::printf(" | bar%s, longest pause %.1f s", marks.c_str(), pause);
    if (frames > 1 && std::getenv("PIXTEST_REUSE")) {
        std::vector<std::vector<int>> unique;
        std::string order;
        double changed = 0, back = 0;
        for (int f = 0; f < frames; f++) {
            auto at = std::find(unique.begin(), unique.end(), r.pictures[f]);
            order += " " + std::to_string(at - unique.begin());
            if (at == unique.end()) unique.push_back(r.pictures[f]);
            for (size_t i = 0; i < r.pixels.size(); i++) changed += r.pictures[f][i] != r.pictures[(f + 1) % frames][i];
        }
        size_t moving = 0;
        for (size_t i = 0; i < r.pixels.size(); i++) {
            bool any = false;
            for (int f = 1; f < frames; f++) any |= r.pictures[f][i] != r.pictures[0][i];
            moving += any;
        }
        std::vector<std::array<int, 5>> boxes;
        for (auto const& x : r.rects) boxes.push_back({x.x, x.y, x.w, x.h, x.color});
        std::sort(boxes.begin(), boxes.end());
        back = static_cast<double>(boxes.size() - (std::unique(boxes.begin(), boxes.end()) - boxes.begin()));
        std::printf("\nREUSE %zu different of %d frames:%s | %.1f%% of pixels change per frame, %.1f%% ever | %.0f objects are copies of another\n", unique.size(), frames, order.c_str(), changed * 100 / frames / r.pixels.size(), moving * 100. / r.pixels.size(), back);
    }
    if (frames > 1) {
        int fixed = static_cast<int>(std::count_if(r.rects.begin(), r.rects.end(), [](pix::Rect const& x) { return x.set == 0; }));
        std::printf(" | frames %zu -> %d, %d ms -> %d ms, always there %d, triggers %d, sets %zu", source.frames.size(), frames,
            std::accumulate(source.delays.begin(), source.delays.end(), 0), std::accumulate(r.delays.begin(), r.delays.end(), 0), fixed, r.triggers, r.sets.size());
    }
    // The real shapes, 8 places per pixel each way.
    int const fine = 8, fw = r.width * fine;
    std::vector<int> real(frames == 1 ? static_cast<size_t>(fw) * r.height * fine : 0, -1);
    int turned = 0, holes = 0, specks = 0;
    // Like the game, which can only draw 16384 objects of a Z layer: past that the first ones come again.
    bool const oneLayer = std::getenv("PIXTEST_ONELAYER");
    std::vector<pix::Rect> drawn;
    for (int n = 0, start = 0; n < objects; n++) {
        auto z = [&](int i) { return oneLayer ? -3 : pix::zLayerOf(i, objects); };
        if (n && z(n) != z(n - 1)) start = n;
        if (n && z(n) < z(n - 1)) std::printf(" | Z LAYERS WRONG");
        drawn.push_back(r.rects[start + (n - start) % 16384]);
    }
    for (auto const& x : drawn) {
        if (frames > 1) break;
        turned += x.turned;
        int fh = r.height * fine, left = x.x, right = x.x + x.w, top = x.y, bottom = x.y + x.h;
        if (x.turned) left = (x.x + x.y) / 2 - 2, right = (x.x + x.w + x.y + x.h) / 2 + 3, top = (x.x - x.y - x.h) / 2 - 2, bottom = (x.x + x.w - x.y) / 2 + 3;
        left = std::max(0, left * fine), right = std::min(fw, right * fine), top = std::max(0, top * fine), bottom = std::min(fh, bottom * fine);
        for (int n = 0; n < std::max(0, bottom - top) * std::max(0, right - left); n++) {
            int i = (top + n / (right - left)) * fw + left + n % (right - left);
            float const seam = .005f;  // the game gets a tiny overlap as well
            float px = (i % fw + .5f) / fine, py = (i / fw + .5f) / fine, u = px + py - 1, v = px - py;
            bool in = x.turned ? u > x.x - x.grow[0] - seam && u < x.x + x.w - 1 + x.grow[1] + seam && v > x.y - x.grow[2] - seam && v < x.y + x.h - 1 + x.grow[3] + seam : px > x.x && px < x.x + x.w && py > x.y && py < x.y + x.h;
            if (in) real[i] = x.color;
        }
    }
    for (int i = 0; i < static_cast<int>(real.size()); i++) {
        int x = i % fw / fine, y = i / fw / fine;
        auto at = [&](int ax, int ay) { return ax < 0 || ay < 0 || ax >= r.width || ay >= r.height ? -1 : r.pixels[ay * r.width + ax]; };
        int sx = x + (i % fw % fine < fine / 2 ? -1 : 1), sy = y + (i / fw % fine < fine / 2 ? -1 : 1);
        specks += real[i] != at(x, y) && (real[i] != at(sx, y) || real[i] != at(x, sy));
        bool solid = real[i] < 0;
        for (int n = 0; n < 9 && solid; n++) {
            int nx = x + n % 3 - 1, ny = y + n / 3 - 1;
            solid = nx >= 0 && ny >= 0 && nx < r.width && ny < r.height && r.pixels[ny * r.width + nx] >= 0;
        }
        holes += solid;
    }
    std::printf(" | turned %d, gaps %d, specks %.3f%%", turned, holes, real.empty() ? 0. : specks * 100. / real.size());
    if (frames > 1) checkFlicker(source, r);
    checkColors(source, r);
    if (std::getenv("PIXTEST_FRAMES")) checkFrames(source, r, options.pixelArt ? pix::findGrid(source) : pix::Grid{});
    // How true one part of the file is, given as x,y,w,h.
    for (auto name : {"PIXTEST_BOX", "PIXTEST_BOX2"}) {
        pix::Area box;
        if (!std::getenv(name) || frames > 1 || std::sscanf(std::getenv(name), "%d,%d,%d,%d", &box.x, &box.y, &box.w, &box.h) != 4) continue;
        auto const& file = source.frames[0];
        int x1 = file.width, y1 = file.height, x2 = 0, y2 = 0;  // empty borders are cut off
        for (int i = 0; i < file.width * file.height; i++) {
            if (file.rgba[i * 4ull + 3] >= 128) x1 = std::min(x1, i % file.width), y1 = std::min(y1, i / file.width), x2 = std::max(x2, i % file.width + 1), y2 = std::max(y2, i / file.width + 1);
        }
        double sum = 0, count = 0;
        for (int y = std::max(y1, box.y); y < std::min(y2, box.y + box.h); y++) {
            for (int x = std::max(x1, box.x); x < std::min(x2, box.x + box.w); x++) {
                auto p = &file.rgba[(static_cast<size_t>(y) * file.width + x) * 4];
                int c = r.pixels[(y - y1) * r.height / (y2 - y1) * r.width + (x - x1) * r.width / (x2 - x1)];
                if (p[3] < 128 || c < 0) continue;
                auto a = lab(p[0], p[1], p[2]), b = lab(r.palette[c].r, r.palette[c].g, r.palette[c].b);
                sum += (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]), count++;
            }
        }
        if (count) std::printf(" | %s %.4f", name[11] ? "EYES" : "FACE", std::sqrt(sum / count));
    }
    std::printf(" | background %s%s\n", options.removeBackground ? "removed" : "kept", options.clearGaps ? ", gaps too" : "");

    int shown = std::min(frames, 6), zoom = std::max(1, 512 / std::max(r.width, r.height)), one = r.width * zoom, w = one * shown, h = r.height * zoom, stride = (w * 3 + 3) / 4 * 4;
    std::vector<uint8_t> file(54 + static_cast<size_t>(stride) * h);
    auto put = [&](int at, int value) { std::memcpy(&file[at], &value, 4); };
    file[0] = 'B', file[1] = 'M', put(2, static_cast<int>(file.size())), put(10, 54), put(14, 40), put(18, w), put(22, h);
    file[26] = 1, file[28] = 24;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int p = frames == 1 ? real[y * fine / zoom * fw + x * fine / zoom] : r.pictures[x / one * frames / shown][y / zoom * r.width + x % one / zoom];
            bool dark = (x / 8 + y / 8) % 2;
            pix::Color c = p >= 0 ? r.palette[p] : dark ? pix::Color{70, 70, 120} : pix::Color{90, 90, 150};
            if (!r.shown.empty() && !r.shapes.empty()) {
                pix::Color back = dark ? pix::Color{70, 70, 120} : pix::Color{90, 90, 150};
                auto s = &r.shown[x / one * frames / shown][(static_cast<size_t>(y) * r.shownHeight / h * r.shownWidth + x % one * r.shownWidth / one) * 4];
                auto mix = [&](int a, int b) { return static_cast<uint8_t>((a * s[3] + b * (255 - s[3])) / 255); };
                c = {mix(s[0], back.r), mix(s[1], back.g), mix(s[2], back.b)};
            }
            auto to = &file[54 + static_cast<size_t>(h - 1 - y) * stride + x * 3];
            to[0] = c.b, to[1] = c.g, to[2] = c.r;
        }
    }
    std::ofstream(argv[6], std::ios::binary).write(reinterpret_cast<char const*>(file.data()), static_cast<std::streamsize>(file.size()));
    return exact && fits ? 0 : 1;
}
