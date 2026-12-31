// shapes <file> <level> <seconds> <shapes.bin> <angles 0/1> <out.bmp> <id,id,...>
// Starts with what the converter makes and lets objects become other shapes of the game, of any size (and angle), always with
// the same number of objects. Tells how close the picture gets, so that sets of shapes can be compared.
#include "../src/Converter.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using Vec = std::array<float, 3>;
constexpr int kTable = 64;

struct Kind {
    int id;
    bool soft;
    std::vector<float> alpha;
};

// Mixing colors is linear in this space, as it is in the game, and distances are roughly what one sees.
Vec toSpace(float r, float g, float b) {
    float y = .299f * r + .587f * g + .114f * b;
    return {y, (b - y) * .45f, (r - y) * .55f};
}
Vec fromSpace(Vec c) {
    float y = c[0], b = y + c[1] / .45f, r = y + c[2] / .55f;
    return {r, (y - .299f * r - .114f * b) / .587f, b};
}
Vec clamped(Vec c) {
    auto rgb = fromSpace(c);
    for (float& v : rgb) v = std::clamp(v, 0.f, 1.f);
    return toSpace(rgb[0], rgb[1], rgb[2]);
}

struct Object {
    int kind = 0;
    float x = 0, y = 0, w = 1, h = 1, turn = 0;  // middle, half sizes, radians
    Vec color{};
};

struct Rng {
    uint32_t s = 88172645;
    uint32_t next() { return s ^= s << 13, s ^= s >> 17, s ^= s << 5; }
    float unit() { return (next() >> 8) / 16777216.f; }
    float spread() { return (unit() + unit() + unit()) * 2 / 3 - 1; }
    int below(int n) { return static_cast<int>(next() % static_cast<uint32_t>(std::max(1, n))); }
};

struct Fit {
    int w = 0, h = 0;
    std::vector<Vec> want;
    std::vector<char> solid;
    std::vector<Kind> kinds;
    std::vector<Object> objects;  // from the bottom up
    struct Layer { int n; float a; };
    std::vector<std::vector<Layer>> stacks;
    std::vector<float> error;
    Rng rng;
    static constexpr float kHole = .6f;

    struct Cell { int i; float a; };
    void cells(Object const& o, std::vector<Cell>& out) const {
        out.clear();
        float c = std::cos(o.turn), s = std::sin(o.turn);
        float rx = std::abs(c) * o.w + std::abs(s) * o.h, ry = std::abs(s) * o.w + std::abs(c) * o.h;
        int x1 = std::max(0, static_cast<int>(std::floor(o.x - rx))), x2 = std::min(w - 1, static_cast<int>(std::ceil(o.x + rx)));
        int y1 = std::max(0, static_cast<int>(std::floor(o.y - ry))), y2 = std::min(h - 1, static_cast<int>(std::ceil(o.y + ry)));
        auto const& k = kinds[o.kind];
        for (int y = y1; y <= y2; y++) {
            for (int x = x1; x <= x2; x++) {
                float dx = x + .5f - o.x, dy = y + .5f - o.y;
                float u = (dx * c + dy * s) / o.w, v = (dy * c - dx * s) / o.h;
                if (u <= -1 || v <= -1 || u >= 1 || v >= 1) continue;
                float a = k.alpha[static_cast<int>((v + 1) * kTable / 2) * kTable + static_cast<int>((u + 1) * kTable / 2)];
                if (!k.soft) a = a >= .5f ? 1.f : 0.f;
                if (a > .01f) out.push_back({y * w + x, a});
            }
        }
    }
    // The picture at a place, without object `skip`, or only what is above or below it.
    bool under(int i, int below, Vec& out) const {
        auto const& st = stacks[i];
        Vec sum{};
        float left = 1;
        for (int n = static_cast<int>(st.size()) - 1; n >= 0 && left > .004f; n--) {
            if (st[n].n >= below) continue;
            for (int k = 0; k < 3; k++) sum[k] += left * st[n].a * objects[st[n].n].color[k];
            left *= 1 - st[n].a;
        }
        out = sum;
        return left < .5f;
    }
    static float apart(Vec const& a, Vec const& b) { return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]); }
    float errorAt(int i) const {
        Vec c;
        bool covered = under(i, 1 << 30, c);
        if (!solid[i]) return stacks[i].empty() ? 0 : kHole;
        return covered ? apart(c, want[i]) : kHole;
    }
    void put(int n, std::vector<Cell> const& at) {
        for (auto const& c : at) {
            auto& st = stacks[c.i];
            st.insert(std::lower_bound(st.begin(), st.end(), n, [](Layer const& l, int v) { return l.n < v; }), {n, c.a});
        }
    }
    void take(int n, std::vector<Cell> const& at) {
        for (auto const& c : at) std::erase_if(stacks[c.i], [&](Layer const& l) { return l.n == n; });
    }
    // The best color of object n at these places and the error there. It must not be in the stacks.
    double best(int n, std::vector<Cell> const& at, Vec& color) const {
        double num[3] = {}, den = 0;
        thread_local std::vector<std::pair<Vec, float>> rest;
        rest.clear();
        double fixed = 0;
        for (auto const& c : at) {
            auto const& st = stacks[c.i];
            Vec sum{};
            float left = 1, mine = 0;
            bool done = false;
            for (int k = static_cast<int>(st.size()) - 1; k >= 0 || !done;) {
                if (!done && (k < 0 || st[k].n < n)) {
                    mine = left * c.a, left *= 1 - c.a, done = true;
                    if (left < .004f || k < 0) break;
                    continue;
                }
                for (int q = 0; q < 3; q++) sum[q] += left * st[k].a * objects[st[k].n].color[q];
                left *= 1 - st[k].a;
                if (left < .004f) break;
                k--;
            }
            if (!solid[c.i]) { fixed += kHole; rest.push_back({{}, -1.f}); continue; }
            if (left > .5f) { fixed += kHole; rest.push_back({{}, -1.f}); continue; }
            Vec r{want[c.i][0] - sum[0], want[c.i][1] - sum[1], want[c.i][2] - sum[2]};
            rest.push_back({r, mine});
            for (int q = 0; q < 3; q++) num[q] += mine * r[q];
            den += mine * mine;
        }
        if (den > 1e-6) color = clamped({static_cast<float>(num[0] / den), static_cast<float>(num[1] / den), static_cast<float>(num[2] / den)});
        double sum = fixed;
        for (auto const& [r, m] : rest) {
            if (m < 0) continue;
            for (int q = 0; q < 3; q++) sum += (r[q] - m * color[q]) * (r[q] - m * color[q]);
        }
        return sum;
    }
    double total() const {
        double sum = 0;
        for (float e : error) sum += e;
        return sum;
    }
    void vary(Object& o, bool angles, float size) {
        int what = rng.below(angles ? 7 : 5);
        if (what == 0) o.x += rng.spread() * size, o.y += rng.spread() * size;
        else if (what == 1 || what == 2) {
            // One side moves, the opposite one stays.
            float by = rng.spread() * size / 2;
            bool across = what == 1;
            float sign = rng.below(2) ? 1.f : -1.f;
            (across ? o.w : o.h) += by;
            float dx = across ? by * sign : 0, dy = across ? 0 : by * sign;
            o.x += dx * std::cos(o.turn) - dy * std::sin(o.turn), o.y += dx * std::sin(o.turn) + dy * std::cos(o.turn);
        }
        else if (what == 3) o.w *= std::exp(rng.spread() * .3f), o.h *= std::exp(rng.spread() * .3f);
        else if (what == 4) {
            if (kinds.size() > 1) o.kind = rng.below(static_cast<int>(kinds.size()));
            if (!angles) o.turn = kinds[o.kind].id == 211 ? 0 : rng.below(4) * 1.5707963f;
            else if (rng.below(2)) o.turn += rng.below(4) * 1.5707963f;
        }
        else o.turn += rng.spread() * (what == 5 ? .15f : 1.2f);
        o.w = std::clamp(o.w, .5f, w * 1.f), o.h = std::clamp(o.h, .5f, h * 1.f);
    }
};

int main(int argc, char** argv) {
    if (argc < 8) return 2;
    std::string name = argv[1], text;
    auto source = pix::load(std::wstring(name.begin(), name.end()), text);
    if (!text.empty()) return std::printf("%s\n", text.c_str()), 1;
    pix::Options options;
    options.autoLevel = static_cast<float>(std::atof(argv[2]));
    auto r = pix::convert(source, options);
    if (!r.error.empty()) return 1;
    bool const angles = std::atoi(argv[5]) != 0;

    Fit fit;
    {
        std::map<int, Kind> all;
        std::ifstream in(argv[4], std::ios::binary);
        for (int32_t id; in.read(reinterpret_cast<char*>(&id), 4);) {
            std::vector<uint8_t> bytes(kTable * kTable);
            in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            Kind k{id, false, {}};
            int half = 0, seen = 0;
            for (auto b : bytes) k.alpha.push_back(b / 255.f), half += b > 12 && b < 243, seen += b > 12;
            k.soft = half * 4 > seen;
            all[id] = k;
        }
        std::stringstream list(argv[7]);
        for (std::string part; std::getline(list, part, ',');) {
            if (all.count(std::atoi(part.c_str()))) fit.kinds.push_back(all[std::atoi(part.c_str())]);
        }
    }
    // The original at a finer size than the objects had.
    auto const& image = source.frames[0];
    int x1 = image.width, y1 = image.height, x2 = 0, y2 = 0;
    for (int i = 0; i < image.width * image.height; i++) {
        if (image.rgba[i * 4ull + 3] >= 128) x1 = std::min(x1, i % image.width), y1 = std::min(y1, i / image.width), x2 = std::max(x2, i % image.width + 1), y2 = std::max(y2, i / image.width + 1);
    }
    double const scale = 200. / std::max(x2 - x1, y2 - y1);
    int const w = fit.w = static_cast<int>(std::lround((x2 - x1) * scale)), h = fit.h = static_cast<int>(std::lround((y2 - y1) * scale));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double sum[4] = {};
            int const ax = x1 + static_cast<int>(x / scale), bx = std::max(ax + 1, x1 + static_cast<int>((x + 1) / scale)), ay = y1 + static_cast<int>(y / scale), by = std::max(ay + 1, y1 + static_cast<int>((y + 1) / scale));
            int count = 0;
            for (int sy = ay; sy < std::min(by, image.height); sy++) {
                for (int sx = ax; sx < std::min(bx, image.width); sx++, count++) {
                    auto p = &image.rgba[(static_cast<size_t>(sy) * image.width + sx) * 4];
                    if (p[3] >= 128) sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], sum[3]++;
                }
            }
            bool there = sum[3] * 2 >= count && sum[3] > 0;
            fit.solid.push_back(there);
            fit.want.push_back(there ? toSpace(static_cast<float>(sum[0] / sum[3] / 255), static_cast<float>(sum[1] / sum[3] / 255), static_cast<float>(sum[2] / sum[3] / 255)) : Vec{});
        }
    }
    float const fx = static_cast<float>(w) / r.width, fy = static_cast<float>(h) / r.height;
    std::stable_sort(r.rects.begin(), r.rects.end(), [](pix::Rect const& a, pix::Rect const& b) { return a.layer < b.layer; });
    for (auto const& q : r.rects) {
        auto c = r.palette[q.color];
        Object o;
        o.color = toSpace(c.r / 255.f, c.g / 255.f, c.b / 255.f);
        if (q.turned) {
            float u1 = q.x - q.grow[0], u2 = q.x + q.w - 1 + q.grow[1], v1 = q.y - q.grow[2], v2 = q.y + q.h - 1 + q.grow[3];
            float u = (u1 + u2) / 2, v = (v1 + v2) / 2;
            o.x = ((u + v) / 2 + .5f) * fx, o.y = ((u - v) / 2 + .5f) * fy, o.w = (u2 - u1) / 2.8284f * fx, o.h = (v2 - v1) / 2.8284f * fy, o.turn = .7853982f;
        }
        else o.x = (q.x + q.w / 2.f) * fx, o.y = (q.y + q.h / 2.f) * fy, o.w = q.w / 2.f * fx, o.h = q.h / 2.f * fy;
        fit.objects.push_back(o);
    }
    int const n = static_cast<int>(fit.objects.size());
    fit.stacks.resize(static_cast<size_t>(w) * h);
    std::vector<Fit::Cell> at, next;
    for (int k = 0; k < n; k++) fit.cells(fit.objects[k], at), fit.put(k, at);
    fit.error.resize(fit.stacks.size());
    for (size_t i = 0; i < fit.stacks.size(); i++) fit.error[i] = fit.errorAt(static_cast<int>(i));
    auto fresh = [&](std::vector<Fit::Cell> const& c) { for (auto const& e : c) fit.error[e.i] = fit.errorAt(e.i); };
    auto sumAt = [&](std::vector<Fit::Cell> const& c) { double s = 0; for (auto const& e : c) s += fit.error[e.i]; return s; };
    // What it costs to leave object k out, minus what it costs now. Restores everything.
    double const before = fit.total();

    auto const begin = std::chrono::steady_clock::now();
    double const seconds = std::atof(argv[3]);
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count(); };
    long steps = 0, moved = 0, better = 0;
    std::vector<double> along(fit.error.size());
    for (int round = 0; since() < seconds; round++) {
        // Better places for what helps least.
        std::vector<std::pair<double, int>> loss;
        for (int k = 0; k < n; k++) {
            fit.cells(fit.objects[k], at);
            double now = sumAt(at);
            fit.take(k, at);
            double without = 0;
            for (auto const& e : at) without += fit.errorAt(e.i);
            fit.put(k, at);
            loss.push_back({without - now, k});
        }
        std::sort(loss.begin(), loss.end());
        double sum = 0;
        for (size_t i = 0; i < along.size(); i++) along[i] = sum += fit.error[i];
        int const amount = std::max(2, n / 12);
        for (int m = 0; m < amount && since() < seconds; m++) {
            Object top;
            double gain = 0;
            for (int start = 0; start < 10; start++) {
                int i = std::min(w * h - 1, static_cast<int>(std::lower_bound(along.begin(), along.end(), sum * fit.rng.unit()) - along.begin()));
                Object o;
                o.x = i % w + .5f, o.y = i / w + .5f, o.w = 1 + 8 * fit.rng.unit() * fit.rng.unit(), o.h = 1 + 8 * fit.rng.unit() * fit.rng.unit();
                o.kind = fit.rng.below(static_cast<int>(fit.kinds.size()));
                if (angles) o.turn = fit.rng.unit() * 6.2831853f;
                else if (fit.kinds[o.kind].id != 211) o.turn = fit.rng.below(4) * 1.5707963f;
                fit.cells(o, at);
                double now = sumAt(at) - fit.best(1 << 29, at, o.color);
                for (int t = 0; t < 60; t++, steps++) {
                    auto p = o;
                    fit.vary(p, angles, 6);
                    fit.cells(p, next);
                    if (next.empty()) continue;
                    if (double g = sumAt(next) - fit.best(1 << 29, next, p.color); g > now) now = g, o = p;
                }
                if (now > gain) gain = now, top = o;
            }
            auto [cost, weak] = loss[m];
            if (gain < cost * 1.05 + 1e-3) break;
            // Taken out, everything above moves down, and the new one goes on top.
            fit.cells(fit.objects[weak], at);
            fit.take(weak, at);
            fresh(at);
            for (auto& st : fit.stacks) for (auto& l : st) l.n -= l.n > weak;
            fit.objects.erase(fit.objects.begin() + weak);
            for (auto& l : loss) l.second -= l.second > weak;
            fit.objects.push_back(top);
            fit.cells(top, at);
            fit.put(n - 1, at);
            fresh(at);
            moved++;
        }
        // Small changes to all of them.
        for (int k = 0; k < n * 24 && since() < seconds; k++, steps++) {
            int o = fit.rng.below(n);
            auto p = fit.objects[o];
            fit.vary(p, angles, 4);
            fit.cells(fit.objects[o], at), fit.cells(p, next);
            if (next.empty()) continue;
            double old = sumAt(at);
            // Places of the new one that the old one did not have.
            thread_local std::vector<int> mark;
            mark.resize(fit.stacks.size(), -1);
            static int stamp = 0;
            stamp++;
            for (auto const& e : at) mark[e.i] = stamp;
            for (auto const& e : next) if (mark[e.i] != stamp) old += fit.error[e.i];
            fit.take(o, at);
            double now = fit.best(o, next, p.color);
            stamp++;
            for (auto const& e : next) mark[e.i] = stamp;
            for (auto const& e : at) if (mark[e.i] != stamp) now += fit.errorAt(e.i);
            if (now < old - 1e-6) {
                fit.objects[o] = p;
                fit.put(o, next);
                fresh(at), fresh(next);
                better++;
            }
            else fit.put(o, at);
        }
    }
    std::map<int, int> used;
    int angled = 0;
    for (auto const& o : fit.objects) {
        used[fit.kinds[o.kind].id]++;
        float q = std::fmod(std::abs(o.turn), 1.5707963f);
        angled += q > .02f && q < 1.55f;
    }
    int const count = static_cast<int>(std::count(fit.solid.begin(), fit.solid.end(), char(1)));
    std::printf("%d objects, off by %.4f -> %.4f | %ld tries, %ld placed anew, %ld improved, %d at an angle | used", n, std::sqrt(before / count), std::sqrt(fit.total() / count), steps, moved, better, angled);
    std::vector<std::pair<int, int>> order;
    for (auto [id, c] : used) order.push_back({c, id});
    std::sort(order.rbegin(), order.rend());
    for (auto [c, id] : order) std::printf(" %d:%d", id, c);
    // As the game draws it: smooth, three times as fine.
    int const z = 3, W = w * z, H = h * z, stride = (W * 3 + 3) / 4 * 4;
    std::vector<uint8_t> file(54 + static_cast<size_t>(stride) * H);
    std::vector<Vec> big(static_cast<size_t>(W) * H, {.25f, .1f, 0});
    std::vector<char> covered(big.size());
    Fit fine;
    fine.w = W, fine.h = H, fine.kinds = fit.kinds;
    for (auto o : fit.objects) {
        o.x *= z, o.y *= z, o.w *= z, o.h *= z;
        fine.cells(o, at);
        for (auto const& c : at) {
            for (int q = 0; q < 3; q++) big[c.i][q] = big[c.i][q] * (1 - c.a) + o.color[q] * c.a;
            covered[c.i] |= c.a > .5f;
        }
    }
    int holes = 0;
    for (int i = 0; i < W * H; i++) holes += !covered[i] && fit.solid[i / W / z * w + i % W / z];
    std::printf(" | holes %.3f%%\n", holes * 100. / (W * H));
    auto set = [&](int p, int value) { std::memcpy(&file[p], &value, 4); };
    file[0] = 'B', file[1] = 'M', set(2, static_cast<int>(file.size())), set(10, 54), set(14, 40), set(18, W), set(22, H), file[26] = 1, file[28] = 24;
    for (int i = 0; i < W * H; i++) {
        auto rgb = fromSpace(big[i]);
        auto to = &file[54 + static_cast<size_t>(H - 1 - i / W) * stride + i % W * 3];
        for (int q = 0; q < 3; q++) to[q] = static_cast<uint8_t>(std::lround(std::clamp(rgb[2 - q], 0.f, 1.f) * 255));
    }
    std::ofstream(argv[6], std::ios::binary).write(reinterpret_cast<char const*>(file.data()), static_cast<std::streamsize>(file.size()));
}
