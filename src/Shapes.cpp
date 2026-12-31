#include "Shapes.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <map>
#include <thread>

namespace pix {
float fadeOf(int kind, float u, float v) {
    // How solid the game's gradient is on its way from clear to full.
    static constexpr float curve[] = {.004f, .055f, .122f, .192f, .278f, .373f, .475f, .569f, .659f, .737f, .824f, .914f, 1.f};
    if (kind == Shape::Solid) return 1;
    float at = kind == Shape::Fade ? v : kind == Shape::Corner ? 1 - std::hypot(1 - u, 1 - v) : std::hypot(u, v);
    at = std::clamp(at, 0.f, 1.f) * 12;
    int n = std::min(11, static_cast<int>(at));
    return at <= 0 ? 0 : curve[n] + (curve[n + 1] - curve[n]) * (at - n);
}

namespace {
    using Vec = std::array<float, 3>;
    constexpr float kHole = .6f;      // for seeing through the picture, or for covering what should be clear
    constexpr int kMargin = 6;        // room around the picture, so that nothing can stick out unnoticed
    constexpr int kKinds = 4;
    constexpr float kQuarter = 1.5707963f;
    constexpr float kOverlap = .2f;   // in places of the last pass
    constexpr double kFiner = .5;      // how much of the work the last pass gets, compared to the first

    template <class Action>
    void parallel(int count, Action&& action) {
        std::atomic<int> next = 0;
        auto work = [&] {
            for (int i; (i = next++) < count;) action(i);
        };
        std::vector<std::thread> threads;
        int most = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u));
        for (int n = 1; n < std::min(count, most); n++) threads.emplace_back(work);
        work();
        for (auto& thread : threads) thread.join();
    }

    // Colors mix in a straight line here, just as in the game, and distances are roughly what one sees.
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
    Color toColor(Vec c) {
        auto rgb = fromSpace(c);
        auto byte = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
        return {byte(rgb[0]), byte(rgb[1]), byte(rgb[2])};
    }
    Vec toSpace(Color c) { return toSpace(c.r / 255.f, c.g / 255.f, c.b / 255.f); }

    struct Object {
        int kind = 0, set = 0, z = 0;
        float x = 0, y = 0, w = 1, h = 1, turn = 0;  // middle, half sizes, radians clockwise
        Vec color{};
    };

    struct Rng {
        uint32_t s;
        explicit Rng(uint32_t seed) : s(seed * 2654435761u + 88172645u) { if (!s) s = 1; }
        uint32_t next() { return s ^= s << 13, s ^= s >> 17, s ^= s << 5; }
        float unit() { return static_cast<float>(next() >> 8) / 16777216.f; }
        float spread() { return (unit() + unit() + unit()) * 2 / 3 - 1; }
        int below(int n) { return static_cast<int>(next() % static_cast<uint32_t>(std::max(1, n))); }
    };

    struct Cell { int i; float a; };
    struct Layer { int n; float a; };

    struct Fit {
        int w = 0, h = 0, frames = 1;
        size_t area = 0;
        float longestFade = 1e9f, thinnest = .5f;
        std::vector<Vec> want;
        std::vector<char> solid;
        std::vector<Object> objects;
        std::vector<std::vector<int>> seenIn;  // the frames of each set
        std::vector<std::vector<Layer>> stacks;  // for every place in every frame, from the bottom up
        std::vector<Vec> shown;  // what can be seen there
        std::vector<float> gap, error;  // how much shines through, and how far off it is

        // The places it covers. False if it reaches out of the picture.
        bool cells(Object const& o, std::vector<Cell>& out) const {
            out.clear();
            float c = std::cos(o.turn), s = std::sin(o.turn);
            float rx = std::abs(c) * o.w + std::abs(s) * o.h, ry = std::abs(s) * o.w + std::abs(c) * o.h;
            if (o.x - rx < 0 || o.y - ry < 0 || o.x + rx > w || o.y + ry > h) return false;
            int x1 = static_cast<int>(o.x - rx), x2 = std::min(w - 1, static_cast<int>(o.x + rx)), y1 = static_cast<int>(o.y - ry), y2 = std::min(h - 1, static_cast<int>(o.y + ry));
            float const cu = c / o.w, su = s / o.w, cv = c / o.h, sv = s / o.h;
            for (int y = y1; y <= y2; y++) {
                float dy = y + .5f - o.y, dx = x1 + .5f - o.x;
                float u = dx * cu + dy * su, v = dy * cv - dx * sv;
                for (int x = x1; x <= x2; x++, u += cu, v -= sv) {
                    if (u <= -1 || v <= -1 || u >= 1 || v >= 1) continue;
                    float a = o.kind ? fadeOf(o.kind, (u + 1) / 2, (v + 1) / 2) : 1.f;
                    if (a > .012f) out.push_back({y * w + x, a});
                }
            }
            return !out.empty();
        }
        // What is seen without object `skip`.
        void look(size_t i, int skip, Vec& sum, float& left) const {
            sum = {}, left = 1;
            auto const& stack = stacks[i];
            for (size_t n = stack.size(); n-- > 0 && left > .004f;) {
                if (stack[n].n == skip) continue;
                auto const& c = objects[stack[n].n].color;
                float a = left * stack[n].a;
                for (int q = 0; q < 3; q++) sum[q] += a * c[q];
                left *= 1 - stack[n].a;
            }
            if (left <= .004f) left = 0;
        }
        float off(size_t i, Vec const& sum, float left) const {
            if (!solid[i]) return kHole * (1 - left);
            float out = kHole * left;
            for (int q = 0; q < 3; q++) {
                float d = want[i][q] * (1 - left) - sum[q];
                out += d * d;
            }
            return out;
        }
        template <class Action>
        void each(int set, std::vector<Cell> const& at, Action&& action) const {
            for (int f : seenIn[set]) {
                for (auto const& c : at) action(f * area + c.i, c.a);
            }
        }
        void fresh(int set, std::vector<Cell> const& at) {
            each(set, at, [&](size_t i, float) { look(i, -1, shown[i], gap[i]), error[i] = off(i, shown[i], gap[i]); });
        }
        void put(int n, std::vector<Cell> const& at) {
            int const z = objects[n].z;
            each(objects[n].set, at, [&](size_t i, float a) {
                auto& s = stacks[i];
                s.insert(std::upper_bound(s.begin(), s.end(), z, [&](int v, Layer const& l) { return v < objects[l.n].z; }), {n, a});
            });
        }
        void take(int n, std::vector<Cell> const& at) {
            each(objects[n].set, at, [&](size_t i, float) { std::erase_if(stacks[i], [&](Layer const& l) { return l.n == n; }); });
        }
        // How much more is off once this one, which must not be in there yet, is added in its best color. Less than 0 is good.
        double value(Object& o, std::vector<Cell> const& at, bool onTop, std::vector<std::array<float, 4>>& rest) const {
            double num[3] = {}, den = 0, sum = 0;
            rest.clear();
            each(o.set, at, [&](size_t i, float a) {
                Vec under;
                float left, mine;
                if (onTop) {
                    mine = a, left = gap[i] * (1 - a);
                    for (int q = 0; q < 3; q++) under[q] = shown[i][q] * (1 - a);
                }
                else {
                    auto const& stack = stacks[i];
                    under = {}, left = 1, mine = 0;
                    bool in = false;
                    for (size_t n = stack.size(); left > .004f;) {
                        if (!in && (n == 0 || objects[stack[n - 1].n].z < o.z)) {
                            mine = left * a, left *= 1 - a, in = true;
                            continue;
                        }
                        if (n == 0) break;
                        n--;
                        auto const& c = objects[stack[n].n].color;
                        float part = left * stack[n].a;
                        for (int q = 0; q < 3; q++) under[q] += part * c[q];
                        left *= 1 - stack[n].a;
                    }
                    if (left <= .004f) left = 0;
                }
                sum -= error[i];
                if (!solid[i]) return void(sum += kHole * (1 - left));
                sum += kHole * left;
                std::array<float, 4> r;
                for (int q = 0; q < 3; q++) r[q] = want[i][q] * (1 - left) - under[q], num[q] += mine * r[q];
                r[3] = mine, den += mine * mine;
                rest.push_back(r);
            });
            if (den > 1e-6) o.color = clamped({static_cast<float>(num[0] / den), static_cast<float>(num[1] / den), static_cast<float>(num[2] / den)});
            for (auto const& r : rest) {
                for (int q = 0; q < 3; q++) {
                    float d = r[q] - r[3] * o.color[q];
                    sum += d * d;
                }
            }
            return sum;
        }
        // What would be lost without it.
        double loss(int n, std::vector<Cell>& at) const {
            cells(objects[n], at);
            double sum = 0;
            each(objects[n].set, at, [&](size_t i, float) {
                Vec c;
                float left;
                look(i, n, c, left);
                sum += off(i, c, left) - error[i];
            });
            return sum;
        }
        void vary(Object& o, Rng& rng, float size) const {
            int const what = rng.below(8);
            if (what == 0) o.x += rng.spread() * size, o.y += rng.spread() * size;
            else if (what < 4) {
                // One side moves, the opposite one stays.
                bool const across = rng.below(2) != 0;
                float const by = rng.spread() * size / 2, sign = rng.below(2) ? 1.f : -1.f, dx = across ? by * sign : 0, dy = across ? 0 : by * sign;
                (across ? o.w : o.h) += by;
                o.x += dx * std::cos(o.turn) - dy * std::sin(o.turn), o.y += dx * std::sin(o.turn) + dy * std::cos(o.turn);
            }
            else if (what == 4) o.w *= std::exp(rng.spread() * .3f), o.h *= std::exp(rng.spread() * .3f);
            else if (what == 5) {
                o.kind = rng.below(3) ? rng.below(kKinds) : 0;
                o.turn += static_cast<float>(rng.below(4)) * kQuarter;
            }
            else o.turn += rng.spread() * (what == 6 ? .15f : 1.2f);
            float const most = o.kind ? longestFade / 2 : 1e9f;
            o.w = std::clamp(o.w, thinnest, most), o.h = std::clamp(o.h, thinnest, most);
        }
        double total() const {
            double sum = 0;
            for (float e : error) sum += e;
            return sum;
        }
    };

    // Closes slits that are thinner than a place. They can only be next to an edge, so that is where to look: whatever has a color there
    // that the original has nowhere around is a slit, and the edge moves over it.
    struct Mender {
        static constexpr int kBin = 6, kDeep = 12;
        static constexpr float kStep = .1f, kRoom = 4.5f;
        Fit const& fit;
        std::vector<Object>& objects;  // from the bottom up
        int across, down;
        std::vector<std::vector<int>> bins;
        std::vector<std::vector<char>> seen;
        std::vector<std::array<float, 2>> turns;

        Mender(Fit const& f, std::vector<Object>& o) : fit(f), objects(o), across(f.w / kBin + 1), down(f.h / kBin + 1), bins(static_cast<size_t>(across) * down) {
            for (auto const& in : fit.seenIn) {
                seen.emplace_back(fit.frames);
                for (int frame : in) seen.back()[frame] = 1;
            }
            for (int k = 0; k < static_cast<int>(objects.size()); k++) {
                auto const& p = objects[k];
                float const c = std::cos(p.turn), s = std::sin(p.turn), rx = std::abs(c) * p.w + std::abs(s) * p.h + kRoom, ry = std::abs(s) * p.w + std::abs(c) * p.h + kRoom;
                turns.push_back({c, s});
                auto bin = [](float v, int most) { return std::clamp(static_cast<int>(v / kBin), 0, most - 1); };
                for (int y = bin(p.y - ry, down); y <= bin(p.y + ry, down); y++) {
                    for (int x = bin(p.x - rx, across); x <= bin(p.x + rx, across); x++) bins[static_cast<size_t>(y) * across + x].push_back(k);
                }
            }
        }
        // How wrong it looks there, if object `wide` reached that far.
        float wrong(int frame, float x, float y, int wide) const {
            int const cx = static_cast<int>(x), cy = static_cast<int>(y);
            if (x < 1 || y < 1 || cx >= fit.w - 1 || cy >= fit.h - 1) return 0;
            Vec low{9, 9, 9}, high{-9, -9, -9};
            int solid = 0;
            for (int i = 0; i < 9; i++) {
                size_t const at = frame * fit.area + static_cast<size_t>(cy + i / 3 - 1) * fit.w + cx + i % 3 - 1;
                if (!fit.solid[at]) continue;
                solid++;
                for (int q = 0; q < 3; q++) low[q] = std::min(low[q], fit.want[at][q]), high[q] = std::max(high[q], fit.want[at][q]);
            }
            bool const outline = solid && solid < 9;
            if (outline && fit.solid[frame * fit.area + static_cast<size_t>(cy) * fit.w + cx]) return 0;
            Vec sum{};
            float left = 1;
            auto const& bin = bins[static_cast<size_t>(cy / kBin) * across + cx / kBin];
            for (size_t n = bin.size(); n-- > 0 && left > .004f;) {
                int const k = bin[n];
                auto const& p = objects[k];
                if (!seen[p.set][frame]) continue;
                float const dx = x - p.x, dy = y - p.y, u = (dx * turns[k][0] + dy * turns[k][1]) / p.w, v = (dy * turns[k][0] - dx * turns[k][1]) / p.h;
                if (k != wide && (u <= -1 || v <= -1 || u >= 1 || v >= 1)) continue;
                float const a = p.kind ? fadeOf(p.kind, std::clamp((u + 1) / 2, 0.f, 1.f), std::clamp((v + 1) / 2, 0.f, 1.f)) : 1.f;
                for (int q = 0; q < 3; q++) sum[q] += left * a * p.color[q];
                left *= 1 - a;
            }
            if (!solid || outline) return (1 - left) * (1 - left);
            float out = left * left;
            for (int q = 0; q < 3; q++) {
                float const d = std::max({0.f, low[q] - .03f - sum[q], sum[q] - high[q] - .03f});
                out += d * d;
            }
            return out;
        }
        // Goes along one side, a bit outside. False if action() has seen enough.
        template <class Action>
        void along(int k, int side, Action&& action) const {
            auto const& p = objects[k];
            float const c = turns[k][0], s = turns[k][1], sign = side & 1 ? 1.f : -1.f, half = side < 2 ? p.h : p.w, reach = side < 2 ? p.w : p.h;
            int const steps = std::clamp(static_cast<int>(half * 4), 3, 400);
            for (int n = 0; n < steps; n++) {
                float const t = ((n + .5f) / steps * 2 - 1) * half;
                bool go = true;
                for (int deep = 0; deep < kDeep && go; deep++) {
                    float const away = sign * (reach + (deep + .5f) * kStep), u = side < 2 ? away : t, v = side < 2 ? t : away;
                    go = action(p.x + u * c - v * s, p.y + u * s + v * c, deep, 2 * half / steps);
                }
            }
        }
        void run(std::function<bool()> const& stopped) {
            int const n = static_cast<int>(objects.size());
            // What moves is there in many frames that look much the same. A few of them tell enough.
            std::vector<std::vector<int>> some;
            for (auto const& in : fit.seenIn) {
                some.emplace_back();
                size_t const count = std::min<size_t>(in.size(), 4);
                for (size_t m = 0; m < count; m++) some.back().push_back(in[m * in.size() / count]);
            }
            for (int pass = 0; pass < (fit.frames > 1 ? 2 : 3); pass++) {
                std::vector<char> suspect(n * 4ull);
                parallel(n, [&](int k) {
                    if (stopped()) return;
                    for (int side = 0; side < 4; side++) {
                        for (int frame : some[objects[k].set]) {
                            if (suspect[k * 4 + side]) break;
                            along(k, side, [&](float x, float y, int deep, float) {
                                if (deep % 3 == 0 && !suspect[k * 4 + side] && wrong(frame, x, y, -1) > .003f) suspect[k * 4 + side] = 1;
                                return !suspect[k * 4 + side];
                            });
                        }
                    }
                });
                std::vector<int> found, by(n * 4ull);
                for (int i = 0; i < n * 4; i++) {
                    if (suspect[i]) found.push_back(i);
                }
                parallel(static_cast<int>(found.size()), [&](int m) {
                    if (stopped()) return;
                    int const i = found[m], k = i / 4, side = i % 4;
                    std::array<double, kDeep> gain{};
                    for (int frame : some[objects[k].set]) {
                        along(k, side, [&](float x, float y, int deep, float length) {
                            gain[deep] += (wrong(frame, x, y, -1) - wrong(frame, x, y, k) - 2e-5) * length * kStep;
                            return true;
                        });
                    }
                    double sum = 0, best = 2e-4;
                    for (int deep = 0; deep < kDeep; deep++) {
                        if ((sum += gain[deep]) > best) best = sum, by[i] = deep + 1;
                    }
                });
                if (stopped()) return;
                bool any = false;
                for (int i : found) {
                    if (!by[i]) continue;
                    int const k = i / 4, side = i % 4;
                    auto p = objects[k];
                    float const g = by[i] * kStep / 2, sign = side & 1 ? g : -g, u = side < 2 ? sign : 0, v = side < 2 ? 0 : sign;
                    (side < 2 ? p.w : p.h) += g;
                    p.x += u * turns[k][0] - v * turns[k][1], p.y += u * turns[k][1] + v * turns[k][0];
                    std::vector<Cell> at;
                    if (fit.cells(p, at)) objects[k] = p, any = true;
                }
                if (!any) return;
            }
        }
    };

    // The same shapes, smooth, `zoom` times as fine, as RGBA. Without the margin.
    std::vector<uint8_t> paint(Fit const& fit, std::vector<Object> const& objects, int frame, int zoom) {
        Fit fine;
        fine.w = fit.w * zoom, fine.h = fit.h * zoom;
        std::vector<Vec> color(static_cast<size_t>(fine.w) * fine.h);
        std::vector<float> left(color.size(), 1.f);
        std::vector<Cell> at;
        for (auto o : objects) {
            auto const& in = fit.seenIn[o.set];
            if (!std::binary_search(in.begin(), in.end(), frame)) continue;
            float const z = static_cast<float>(zoom);
            o.x *= z, o.y *= z, o.w *= z, o.h *= z;
            fine.cells(o, at);
            for (auto const& c : at) {
                for (int q = 0; q < 3; q++) color[c.i][q] = color[c.i][q] * (1 - c.a) + o.color[q] * c.a;
                left[c.i] *= 1 - c.a;
            }
        }
        int const m = kMargin * zoom, w = fine.w - 2 * m, h = fine.h - 2 * m;
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                size_t const i = static_cast<size_t>(y + m) * fine.w + x + m;
                float const a = 1 - left[i];
                if (a < .02f) continue;
                auto c = toColor({color[i][0] / a, color[i][1] / a, color[i][2] / a});
                auto to = &out[(static_cast<size_t>(y) * w + x) * 4];
                to[0] = c.r, to[1] = c.g, to[2] = c.b, to[3] = static_cast<uint8_t>(std::lround(a * 255));
            }
        }
        return out;
    }
}

void fitShapes(Result& out, std::vector<Image> const& frames, std::vector<Image> const& finer, int aim, double work, std::function<void(double)> const& progress, std::function<bool()> const& stopped, Live* live) {
    if (frames.empty() || out.rects.empty()) return;
    int iw = frames[0].width, ih = frames[0].height;
    Fit fit;
    // Frames in which the very same objects are seen are one and the same.
    std::vector<int> pictureOf, frameOf;
    std::map<std::vector<char>, int> known;
    for (size_t f = 0; f < frames.size(); f++) {
        std::vector<char> column;
        for (auto const& set : out.sets) column.push_back(set[f]);
        auto [it, isNew] = known.try_emplace(column, static_cast<int>(pictureOf.size()));
        if (isNew) pictureOf.push_back(static_cast<int>(f));
        frameOf.push_back(it->second);
    }
    fit.frames = static_cast<int>(pictureOf.size());
    fit.seenIn.resize(std::max<size_t>(1, out.sets.size()));
    for (size_t s = 0; s < fit.seenIn.size(); s++) {
        for (int f = 0; f < fit.frames; f++) {
            if (out.sets.empty() || out.sets[s][pictureOf[f]]) fit.seenIn[s].push_back(f);
        }
    }
    size_t all = 0, count = 0;
    // Takes the original in, in any size.
    auto look = [&](std::vector<Image> const& images) {
        iw = images[0].width, ih = images[0].height;
        fit.w = iw + 2 * kMargin, fit.h = ih + 2 * kMargin, fit.area = static_cast<size_t>(fit.w) * fit.h;
        all = fit.area * fit.frames, count = 0;
        fit.want.assign(all, {}), fit.solid.assign(all, 0), fit.shown.assign(all, {}), fit.gap.assign(all, 1.f), fit.error.assign(all, 0.f);
        fit.stacks.clear(), fit.stacks.resize(all);
        for (int f = 0; f < fit.frames; f++) {
            for (int i = 0; i < iw * ih; i++) {
                auto p = &images[pictureOf[f]].rgba[i * 4ull];
                if (p[3] < 128) continue;
                size_t const at = f * fit.area + static_cast<size_t>(i / iw + kMargin) * fit.w + i % iw + kMargin;
                fit.solid[at] = 1, fit.want[at] = toSpace(Color{p[0], p[1], p[2]}), count++;
            }
        }
        // Large solid ones are placed in pieces. Those that fade cannot be, and the game hides too large objects too early.
        fit.longestFade = std::max(iw, ih) * .6f;
    };
    look(frames);
    if (!count) return;

    float fx = static_cast<float>(iw) / out.width, fy = static_cast<float>(ih) / out.height;
    auto rects = out.rects;
    std::stable_sort(rects.begin(), rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    for (auto const& r : rects) {
        Object o;
        o.color = toSpace(out.palette[r.color]), o.set = r.set, o.z = static_cast<int>(fit.objects.size());
        if (r.turned) {
            float u1 = r.x - r.grow[0], u2 = r.x + r.w - 1 + r.grow[1], v1 = r.y - r.grow[2], v2 = r.y + r.h - 1 + r.grow[3];
            float u = (u1 + u2) / 2, v = (v1 + v2) / 2;
            o.x = ((u + v) / 2 + .5f) * fx, o.y = ((u - v) / 2 + .5f) * fy, o.w = (u2 - u1) / 2.8284271f * fx, o.h = (v2 - v1) / 2.8284271f * fy, o.turn = kQuarter / 2;
        }
        else o.x = (r.x + r.w / 2.f) * fx, o.y = (r.y + r.h / 2.f) * fy, o.w = r.w / 2.f * fx, o.h = r.h / 2.f * fy;
        o.x += kMargin, o.y += kMargin;
        fit.objects.push_back(o);
    }
    int n = static_cast<int>(fit.objects.size());
    int top = n;
    auto putAll = [&] {
        std::vector<Cell> at;
        // Those further down come first, so that each one goes on top.
        std::vector<int> order(n);
        for (int k = 0; k < n; k++) order[k] = k;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return fit.objects[a].z < fit.objects[b].z; });
        for (int k : order) {
            auto& o = fit.objects[k];
            if (o.turn != 0) {
                // Those on the edge reach out by a corner. As everywhere, only so far that it fits.
                float const reach = (o.w + o.h) * .7071068f;
                float const over = std::max({0.f, reach - o.x, reach - o.y, o.x + reach - fit.w, o.y + reach - fit.h});
                if (over > 0) o.w = std::max(.5f, o.w - over), o.h = std::max(.5f, o.h - over);
            }
            fit.cells(o, at), fit.put(k, at);
        }
        parallel(fit.frames, [&](int f) {
            for (size_t i = f * fit.area; i < (f + 1) * fit.area; i++) fit.look(i, -1, fit.shown[i], fit.gap[i]), fit.error[i] = fit.off(i, fit.shown[i], fit.gap[i]);
        });
    };
    putAll();
    if (aim > 0 && n > aim) {
        // Too many: those that help least go. What is left makes up for them.
        std::vector<Cell> at;
        std::vector<std::pair<double, int>> losses;
        for (int k = 0; k < n; k++) losses.push_back({fit.loss(k, at), k});
        std::sort(losses.begin(), losses.end());
        for (int i = aim; i < n; i++) fit.objects[losses[i - aim].second].z = -1;
        std::erase_if(fit.objects, [](Object const& o) { return o.z < 0; });
        n = static_cast<int>(fit.objects.size());
        look(frames), putAll();
    }
    else if (aim > n && fit.frames == 1) {
        // Too few: more start as specks that change nothing, so they are the first to be put where one more helps most.
        Rng rng(4321);
        std::vector<Cell> at;
        for (; n < aim; n++) {
            Object o;
            o.w = o.h = .5f, o.z = ++top;
            size_t i = 0;
            for (int t = 0; t < 50 && !fit.solid[i]; t++) i = rng.below(static_cast<int>(fit.area));
            o.x = static_cast<float>(i % fit.w) + .5f, o.y = static_cast<float>(i / fit.w) + .5f, o.color = fit.want[i];
            fit.objects.push_back(o);
            fit.cells(o, at), fit.put(n, at), fit.fresh(0, at);
        }
    }
    out.shapesBefore = static_cast<float>(std::sqrt(fit.total() / count));

    std::vector<double> along;
    std::atomic<long long> done = 0;
    struct Room {
        std::vector<Cell> at, next;
        std::vector<std::array<float, 4>> rest;
    };
    float longest = static_cast<float>(std::max(fit.w, fit.h));
    auto isSmall = [&](Object const& o) { return std::max(o.w, o.h) * 2.9f + 8 < longest / 3; };
    // Tries changes of one object and keeps those that help.
    auto improve = [&](int k, int tries, Rng& rng, Room& room, std::array<float, 4> const& inside) {
        auto best = fit.objects[k];
        fit.cells(best, room.at);
        fit.take(k, room.at), fit.fresh(best.set, room.at);
        double now = fit.value(best, room.at, false, room.rest);
        long long const deep = static_cast<long long>(fit.seenIn[best.set].size());
        long long spent = static_cast<long long>(room.at.size()) * deep * 3;
        for (int t = 0; t < tries; t++) {
            auto p = best;
            fit.vary(p, rng, 4);
            float const reach = std::hypot(p.w, p.h) + 1;
            if (p.x - reach < inside[0] || p.y - reach < inside[1] || p.x + reach > inside[2] || p.y + reach > inside[3]) {
                float const c = std::abs(std::cos(p.turn)), s = std::abs(std::sin(p.turn)), rx = c * p.w + s * p.h + 1, ry = s * p.w + c * p.h + 1;
                if (p.x - rx < inside[0] || p.y - ry < inside[1] || p.x + rx > inside[2] || p.y + ry > inside[3]) continue;
            }
            if (!fit.cells(p, room.next)) continue;
            spent += static_cast<long long>(room.next.size()) * deep;
            if (double v = fit.value(p, room.next, false, room.rest); v < now - 1e-6) now = v, best = p;
        }
        fit.objects[k] = best;
        fit.cells(best, room.at);
        fit.put(k, room.at), fit.fresh(best.set, room.at);
        done += spent;
    };
    std::array<float, 4> const everywhere{-1e9f, -1e9f, 1e9f, 1e9f};
    uint32_t round = 0;
    double const part = finer.empty() ? 1 : .6;
    auto step = [&](bool place) {
        if (place) {
        along.resize(all);
        // Finds places where one more would help most, and gives them those that help least.
        double sum = 0;
        for (size_t i = 0; i < all; i++) along[i] = sum += fit.error[i];
        int const amount = std::max(2, n / 12);
        std::vector<std::pair<double, int>> losses(n);
        std::vector<std::pair<double, Object>> found(amount);
        int const parts = 32;
        parallel(parts, [&](int part) {
            std::vector<Cell> at;
            for (int k = n * part / parts; k < n * (part + 1) / parts; k++) losses[k] = {fit.loss(k, at), k};
        });
        parallel(amount, [&](int m) {
            if (stopped()) return;
            Rng rng(round * 7919 + m + 1);
            Room room;
            long long spent = 0;
            for (int start = 0; start < 8; start++) {
                size_t const i = std::min(all - 1, static_cast<size_t>(std::lower_bound(along.begin(), along.end(), sum * rng.unit()) - along.begin()));
                int const place = static_cast<int>(i % fit.area);
                Object o;
                o.x = place % fit.w + .5f, o.y = place / fit.w + .5f, o.w = 1 + 8 * rng.unit() * rng.unit(), o.h = 1 + 8 * rng.unit() * rng.unit();
                o.kind = rng.below(2) ? rng.below(kKinds) : 0, o.turn = rng.below(3) ? rng.unit() * 4 * kQuarter : static_cast<float>(rng.below(4)) * kQuarter;
                o.z = INT_MAX;
                // One that is seen in this frame. Which one, an object there knows best.
                if (auto const& stack = fit.stacks[i]; fit.frames > 1) o.set = stack.empty() ? fit.objects[rng.below(n)].set : fit.objects[stack[rng.below(static_cast<int>(stack.size()))].n].set;
                if (!fit.cells(o, room.at)) continue;
                double now = fit.value(o, room.at, true, room.rest);
                long long const deep = static_cast<long long>(fit.seenIn[o.set].size());
                for (int t = 0; t < 60; t++) {
                    auto p = o;
                    fit.vary(p, rng, 6);
                    if (!fit.cells(p, room.next)) continue;
                    spent += static_cast<long long>(room.next.size()) * deep;
                    if (static_cast<long long>(room.next.size()) * deep > 60000) continue;
                    if (double v = fit.value(p, room.next, true, room.rest); v < now) now = v, o = p;
                }
                if (now < found[m].first) found[m] = {now, o};
            }
            done += spent;
        });
        std::sort(losses.begin(), losses.end());
        std::stable_sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        Room room;
        for (int m = 0, weak = 0; m < amount && weak < n; m++) {
            auto [gain, o] = found[m];
            if (gain >= 0) break;
            // Others may have come there in the meantime.
            fit.cells(o, room.next);
            gain = fit.value(o, room.next, true, room.rest);
            int const k = losses[weak].second;
            if (-gain < fit.loss(k, room.at) * 1.05 + 1e-3) continue;
            fit.take(k, room.at), fit.fresh(fit.objects[k].set, room.at);
            o.z = ++top;
            fit.value(o, room.next, true, room.rest);
            fit.objects[k] = o;
            fit.put(k, room.next), fit.fresh(o.set, room.next);
            weak++;
        }
        }
        Room room;
        // Small ones change at the same time where they cannot touch each other: each field of a grid is on its own.
        Rng rng(round + 77);
        float const size = longest / 3, sx = rng.unit() * size, sy = rng.unit() * size;
        std::array<std::vector<int>, 25> fields;
        std::vector<int> large;
        for (int k = 0; k < n; k++) {
            auto const& o = fit.objects[k];
            float const c = std::abs(std::cos(o.turn)), s = std::abs(std::sin(o.turn)), rx = c * o.w + s * o.h + 1, ry = s * o.w + c * o.h + 1;
            int const x1 = static_cast<int>(std::floor((o.x - rx + sx) / size)), x2 = static_cast<int>(std::floor((o.x + rx + sx) / size));
            int const y1 = static_cast<int>(std::floor((o.y - ry + sy) / size)), y2 = static_cast<int>(std::floor((o.y + ry + sy) / size));
            if (x1 == x2 && y1 == y2 && x1 >= 0 && y1 >= 0 && x1 < 5 && y1 < 5) fields[y1 * 5 + x1].push_back(k);
            else if (!isSmall(o)) large.push_back(k);
        }
        parallel(25, [&](int f) {
            Rng own(round * 131 + f + 5);
            Room space;
            std::array<float, 4> const inside{f % 5 * size - sx, f / 5 * size - sy, (f % 5 + 1) * size - sx, (f / 5 + 1) * size - sy};
            for (int k : fields[f]) {
                if (stopped()) return;
                improve(k, 24, own, space, inside);
            }
        });
        for (int k : large) {
            if (stopped()) return;
            auto const& o = fit.objects[k];
            double const cells = 4. * o.w * o.h * fit.seenIn[o.set].size();
            if (cells > 400000 && round % 8) continue;
            improve(k, static_cast<int>(std::clamp(60000 / cells, 0., 16.)), rng, room, everywhere);
        }
    };
    auto shownLast = std::chrono::steady_clock::now();
    size_t shownFrame = 0;
    auto show = [&] {
        if (!live || std::chrono::steady_clock::now() - shownLast < std::chrono::milliseconds(50)) return;
        auto objects = fit.objects;
        std::sort(objects.begin(), objects.end(), [](Object const& a, Object const& b) { return a.z < b.z; });
        // A movie runs along while it is made.
        live->show(iw, ih, paint(fit, objects, frameOf[shownFrame++ % frameOf.size()], 1), true);
        shownLast = std::chrono::steady_clock::now();
    };
    for (; done < work && round < 400 && !stopped(); round++) progress(done / work * part), step(true), show();
    if (stopped()) return;
    if (!finer.empty()) {
        // The same shapes over a larger picture.
        float const kx = static_cast<float>(finer[0].width) / iw, ky = static_cast<float>(finer[0].height) / ih, k = std::sqrt(kx * ky);
        look(finer);
        for (auto& o : fit.objects) o.x = (o.x - kMargin) * kx + kMargin, o.y = (o.y - kMargin) * ky + kMargin, o.w *= k, o.h *= k;
        fit.thinnest *= k, fx *= kx, fy *= ky;
        longest = static_cast<float>(std::max(fit.w, fit.h));
        putAll();
        done = 0;
        double const more = work * kFiner;
        for (uint32_t const end = round + 400; done < more && round < end && !stopped(); round++) progress(part + done / more * (1 - part)), step(false), show();
        if (stopped()) return;
    }

    // Whatever does not help at all is left out. Colors become what the game can store.
    {
        Room room;
        for (int k = 0; k < n; k++) {
            if (fit.loss(k, room.at) > 1e-3) continue;
            fit.take(k, room.at), fit.fresh(fit.objects[k].set, room.at);
            fit.objects[k].z = -1;
        }
    }
    std::vector<Object> left;
    for (auto const& o : fit.objects) {
        if (o.z >= 0) left.push_back(o);
    }
    if (left.empty()) return;
    std::sort(left.begin(), left.end(), [](Object const& a, Object const& b) { return a.z < b.z; });
    out.shapesAfter = static_cast<float>(std::sqrt(fit.total() / count));

    std::vector<Cell> at;
    for (auto& o : left) {
        // Side by side at different angles, a hair of what is below would show. A tiny overlap hides that.
        o.color = toSpace(colorOf(closestTone(toColor(o.color))));
        if (o.kind) continue;
        auto wide = o;
        wide.w += 1, wide.h += 1;
        bool inside = fit.cells(wide, at);  // nowhere next to something clear, where it would only get larger
        fit.each(o.set, at, [&](size_t i, float) { inside &= fit.solid[i] != 0; });
        if (inside) o.w += kOverlap, o.h += kOverlap;
    }
    Mender(fit, left).run(stopped);

    // Only what overlaps needs an order.
    std::vector<int> height(all);
    out.shapes.clear();
    for (auto& o : left) {
        auto wide = o;
        wide.kind = 0, wide.w += 1, wide.h += 1;
        if (!fit.cells(wide, at)) {
            // At the edge there is no room to be wider.
            wide = o, wide.kind = 0;
            fit.cells(wide, at);
        }
        int layer = 0;
        fit.each(o.set, at, [&](size_t i, float) { layer = std::max(layer, height[i]); });
        fit.each(o.set, at, [&](size_t i, float) { height[i] = layer + 1; });
        Shape s;
        s.tone = closestTone(toColor(o.color)), s.kind = o.kind, s.set = o.set, s.layer = layer;
        o.color = toSpace(colorOf(s.tone));
        s.x = (o.x - kMargin) / fx, s.y = (o.y - kMargin) / fy;
        // The picture may have been scaled a tiny bit differently in both directions, which hardly shows for turned ones.
        float const c = std::abs(std::cos(o.turn)), sn = std::abs(std::sin(o.turn));
        s.w = 2 * o.w / (fx * c + fy * sn) * (c + sn), s.h = 2 * o.h / (fy * c + fx * sn) * (c + sn);
        s.turn = std::fmod(o.turn / kQuarter * 90 + 3600, 360.f);
        s.turn = std::round(s.turn * 100) / 100;  // less exact, a long one would leave a gap at its ends
        out.shapes.push_back(s);
    }
    std::stable_sort(out.shapes.begin(), out.shapes.end(), [](Shape const& a, Shape const& b) { return a.layer < b.layer; });

    int const zoom = std::clamp((fit.frames > 1 ? 320 : 640) / std::max(iw, ih), 1, 4);
    out.shownWidth = iw * zoom, out.shownHeight = ih * zoom;
    std::vector<std::vector<uint8_t>> painted(fit.frames);
    parallel(fit.frames, [&](int f) { painted[f] = paint(fit, left, f, zoom); });
    out.shown.clear();
    for (int f : frameOf) out.shown.push_back(painted[f]);
    progress(1);
}
}
