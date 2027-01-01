#include "Shapes.hpp"
#include "Work.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <map>

namespace pix {
// The same as std::hypot, bit by bit, only much faster.
static float lengthOf(float x, float y) { return static_cast<float>(std::sqrt(static_cast<double>(x) * x + static_cast<double>(y) * y)); }

float fadeOf(int kind, float u, float v) {
    // How solid the game's gradient is on its way from clear to full.
    static constexpr float curve[] = {.004f, .055f, .122f, .192f, .278f, .373f, .475f, .569f, .659f, .737f, .824f, .914f, 1.f};
    if (kind == Shape::Solid) return 1;
    float at = kind == Shape::Fade ? v : kind == Shape::Corner ? 1 - lengthOf(1 - u, 1 - v) : lengthOf(u, v);
    at = std::clamp(at, 0.f, 1.f) * 12;
    int n = std::min(11, static_cast<int>(at));
    return at <= 0 ? 0 : curve[n] + (curve[n + 1] - curve[n]) * (at - n);
}

namespace {
    using Vec = std::array<float, 3>;
    constexpr float kHole = .6f;      // for seeing through the picture, or for covering what should be clear
    constexpr int kMargin = 6;        // room around the picture, so that nothing can stick out unnoticed. Grows with the picture
    constexpr int kKinds = 4;
    constexpr float kQuarter = 1.5707963f;
    constexpr float kOverlap = .2f;   // in places of the last pass
    constexpr double kFiner = .5;      // how much of the work the last pass gets, compared to the first

    template <class Action>
    void parallel(int count, Action&& action) {
        if (auto crew = Crew::current()) return crew->run(count, action);
        Crew().run(count, action);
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

    // The places an object covers. Keeps its memory.
    class Cells {
        std::vector<Cell> m_room;
        size_t m_count = 0;

    public:
        Cell* start(size_t most) {
            if (m_room.size() < most) m_room.resize(most + most / 2);
            return m_room.data();
        }
        void finish(Cell const* end) { m_count = static_cast<size_t>(end - m_room.data()); }
        Cell const* begin() const { return m_room.data(); }
        Cell const* end() const { return m_room.data() + m_count; }
        Cell const& operator[](size_t n) const { return m_room[n]; }
        size_t size() const { return m_count; }
    };

    // What one place says about an object that is tried there: the color that is missing, how much of the object is seen,
    // how far off the place was before, and what shines through. `mine` is less than 0 where the picture should be clear.
    struct Part { float rest[3], mine, error, hole; };

    constexpr size_t kChunk = 4096;  // places that are worth a thread of their own

    struct Fit {
        int w = 0, h = 0, frames = 1, margin = kMargin;
        size_t area = 0;
        float longestFade = 1e9f, thinnest = .5f;
        std::vector<Vec> want;
        std::vector<char> solid;
        std::vector<Object> objects;
        struct Look { Vec color; int z; };
        std::vector<Look> looks;  // of the objects as they are in the stacks, close together because they are needed all the time
        std::vector<std::vector<int>> seenIn;  // the frames of each set
        std::vector<Small<Layer, 2>> stacks;  // for every place in every frame, from the bottom up
        std::vector<Vec> shown;  // what can be seen there
        std::vector<float> gap, error;  // how much shines through, and how far off it is
        // While an object is changed: 1 where `shown` and `gap` only hold what lies above it, as that stays the same for all tries.
        std::vector<char> mark;

        // The places it covers. False if it reaches out of the picture.
        bool cells(Object const& o, Cells& out) const {
            out.finish(out.begin());
            float c = std::cos(o.turn), s = std::sin(o.turn);
            float rx = std::abs(c) * o.w + std::abs(s) * o.h, ry = std::abs(s) * o.w + std::abs(c) * o.h;
            if (o.x - rx < 0 || o.y - ry < 0 || o.x + rx > w || o.y + ry > h) return false;
            int x1 = static_cast<int>(o.x - rx), x2 = std::min(w - 1, static_cast<int>(o.x + rx)), y1 = static_cast<int>(o.y - ry), y2 = std::min(h - 1, static_cast<int>(o.y + ry));
            float const cu = c / o.w, su = s / o.w, cv = c / o.h, sv = s / o.h;
            if (x2 < x1 || y2 < y1) return false;
            Cell* to = out.start(static_cast<size_t>(x2 - x1 + 1) * (y2 - y1 + 1));
            for (int y = y1; y <= y2; y++) {
                float dy = y + .5f - o.y, dx = x1 + .5f - o.x;
                float u = dx * cu + dy * su, v = dy * cv - dx * sv;
                for (int x = x1; x <= x2; x++, u += cu, v -= sv) {
                    if (u <= -1 || v <= -1 || u >= 1 || v >= 1) {
                        // Once it has left on the far side it does not come back in this row.
                        if ((u >= 1 && cu >= 0) || (u <= -1 && cu <= 0) || (v >= 1 && sv <= 0) || (v <= -1 && sv >= 0)) break;
                        continue;
                    }
                    float a = o.kind ? fadeOf(o.kind, (u + 1) / 2, (v + 1) / 2) : 1.f;
                    if (a > .012f) *to++ = {y * w + x, a};
                }
            }
            out.finish(to);
            return out.size() != 0;
        }
        // Goes on downwards from a height in a stack.
        void down(Small<Layer, 2> const& stack, size_t n, Vec& sum, float& left) const {
            Layer const* list = stack.begin();
            while (n-- > 0 && left > .004f) {
                auto const& c = looks[list[n].n].color;
                float a = left * list[n].a;
                for (int q = 0; q < 3; q++) sum[q] += a * c[q];
                left *= 1 - list[n].a;
            }
        }
        // The same for what is higher than `z`. Returns how many are left below that.
        size_t above(Small<Layer, 2> const& stack, int z, Vec& sum, float& left) const {
            Layer const* list = stack.begin();
            size_t n = stack.size();
            while (n > 0 && left > .004f) {
                auto const& l = looks[list[n - 1].n];
                if (l.z < z) break;
                n--;
                float a = left * list[n].a;
                for (int q = 0; q < 3; q++) sum[q] += a * l.color[q];
                left *= 1 - list[n].a;
            }
            return n;
        }
        size_t countBelow(Small<Layer, 2> const& stack, int z) const {
            size_t n = stack.size();
            for (Layer const* list = stack.begin(); n > 0 && looks[list[n - 1].n].z >= z;) n--;
            return n;
        }
        // What is seen without object `skip`.
        void look(size_t i, int skip, Vec& sum, float& left) const {
            sum = {}, left = 1;
            auto const& stack = stacks[i];
            Layer const* list = stack.begin();
            for (size_t n = stack.size(); n-- > 0 && left > .004f;) {
                if (list[n].n == skip) continue;
                auto const& c = looks[list[n].n].color;
                float a = left * list[n].a;
                for (int q = 0; q < 3; q++) sum[q] += a * c[q];
                left *= 1 - list[n].a;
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
        void each(int set, Cells const& at, Action&& action) const {
            for (int f : seenIn[set]) {
                for (auto const& c : at) action(f * area + c.i, c.a);
            }
        }
        // Calls action(n, i, cell) for all places in all frames of the set, where n counts them. On several threads if there are many.
        template <class Action>
        void spread(int set, Cells const& at, Action&& action) const {
            auto const& in = seenIn[set];
            size_t const size = at.size(), all = size * in.size();
            auto part = [&](size_t from, size_t to) {
                for (size_t n = from; n < to;) {
                    size_t const f = n / size, base = in[f] * area, end = std::min(to, (f + 1) * size);
                    for (Cell const* c = at.begin() + (n - f * size); n < end; n++, c++) action(n, base + c->i, *c);
                }
            };
            if (all < kChunk * 2 || !Crew::current()) return part(0, all);
            int const parts = static_cast<int>(all / kChunk);
            parallel(parts, [&](int p) { part(all * p / parts, all * (p + 1) / parts); });
        }
        void freshAt(size_t i) { look(i, -1, shown[i], gap[i]), error[i] = off(i, shown[i], gap[i]); }
        void fresh(int set, Cells const& at) {
            spread(set, at, [&](size_t, size_t i, Cell const&) { freshAt(i); });
        }
        void putAt(size_t i, int n, float a) {
            auto& s = stacks[i];
            int const z = looks[n].z;
            Layer const* at = s.end();
            while (at != s.begin() && looks[at[-1].n].z > z) --at;
            s.insert(at, {n, a});
        }
        void takeAt(size_t i, int n) {
            auto& s = stacks[i];
            for (size_t k = 0; k < s.size(); k++) {
                if (s[k].n == n) return s.removeAt(k);
            }
        }
        void put(int n, Cells const& at) {
            if (looks.size() < objects.size()) looks.resize(objects.size());
            looks[n] = {objects[n].color, objects[n].z};
            spread(objects[n].set, at, [&](size_t, size_t i, Cell const& c) { putAt(i, n, c.a); });
        }
        void take(int n, Cells const& at) {
            spread(objects[n].set, at, [&](size_t, size_t i, Cell const&) { takeAt(i, n); });
        }

        // What a place says about an object that is seen through `left` of what is above it. `n`: how many are below it.
        Part partOf(size_t i, float a, Vec under, float left, size_t n) const {
            float mine = 0;
            if (left > .004f) {
                mine = left * a, left *= 1 - a;
                down(stacks[i], n, under, left);
            }
            if (left <= .004f) left = 0;
            return partWith(i, under, left, mine);
        }
        Part partWith(size_t i, Vec const& under, float left, float mine) const {
            Part p;
            p.error = error[i];
            if (!solid[i]) return p.mine = -1, p.hole = kHole * (1 - left), p;
            p.hole = kHole * left;
            for (int q = 0; q < 3; q++) p.rest[q] = want[i][q] * (1 - left) - under[q];
            p.mine = mine;
            return p;
        }
        // How much more is off once this one, which must not be in there yet, is added in its best color. Less than 0 is good.
        // If it is not less than `limit`, it may be anything from there on.
        double value(Object& o, Cells const& at, bool onTop, std::vector<Part>& parts, double limit = 1e300) const {
            size_t const all = at.size() * seenIn[o.set].size();
            if (parts.size() < all) parts.resize(all + all / 2);
            Part* const out = parts.data();
            if (onTop) spread(o.set, at, [&](size_t k, size_t i, Cell const& c) {
                Vec under;
                for (int q = 0; q < 3; q++) under[q] = shown[i][q] * (1 - c.a);
                out[k] = partWith(i, under, gap[i] * (1 - c.a), c.a);
            });
            else spread(o.set, at, [&](size_t k, size_t i, Cell const& c) {
                if (mark[c.i]) {
                    bool const through = c.a < 1 && gap[i] * (1 - c.a) > .004f;
                    out[k] = partOf(i, c.a, shown[i], gap[i], through ? countBelow(stacks[i], o.z) : 0);
                    return;
                }
                Vec under{};
                float left = 1;
                size_t const n = above(stacks[i], o.z, under, left);
                out[k] = partOf(i, c.a, under, left, n);
            });
            return settle(o, out, all, limit);
        }
        // Adds up the parts and gives the object its best color.
        double settle(Object& o, Part* parts, size_t count, double limit) const {
            double num[3] = {}, den = 0, sum = 0, squares = 0;
            size_t kept = 0;
            for (size_t n = 0; n < count; n++) {
                Part const p = parts[n];
                sum -= p.error;
                sum += p.hole;
                if (p.mine < 0) continue;
                for (int q = 0; q < 3; q++) num[q] += p.mine * p.rest[q];
                den += p.mine * p.mine;
                squares += p.rest[0] * p.rest[0] + p.rest[1] * p.rest[1] + p.rest[2] * p.rest[2];
                parts[kept++] = p;
            }
            // From here on it only gets more. No color can do better than this, which is known without looking at every place again.
            if (sum >= limit) return sum;
            if (den > 1e-6) {
                double const least = sum + squares - (num[0] * num[0] + num[1] * num[1] + num[2] * num[2]) / den;
                if (least - squares * 1e-5 - 1e-6 >= limit) return limit;
                o.color = clamped({static_cast<float>(num[0] / den), static_cast<float>(num[1] / den), static_cast<float>(num[2] / den)});
            }
            for (size_t n = 0; n < kept; n++) {
                auto const& p = parts[n];
                for (int q = 0; q < 3; q++) {
                    float d = p.rest[q] - p.mine * o.color[q];
                    sum += d * d;
                }
                if (n % 64 == 63 && sum >= limit) return sum;
            }
            return sum;
        }

        // Takes object n out to try changes of it, with marks where it was. Gives it its best color and returns its value.
        double lift(int n, Object& o, Cells const& at, std::vector<Part>& parts) {
            size_t const all = at.size() * seenIn[o.set].size();
            if (parts.size() < all) parts.resize(all + all / 2);
            Part* const out = parts.data();
            spread(o.set, at, [&](size_t k, size_t i, Cell const& c) {
                Vec sum{};
                float left = 1;
                takeAt(i, n);
                size_t const below = above(stacks[i], o.z, sum, left);
                Vec without = sum;
                float open = left;
                down(stacks[i], below, without, open);
                error[i] = off(i, without, open <= .004f ? 0 : open);
                out[k] = partOf(i, c.a, sum, left, below);
                shown[i] = sum, gap[i] = left;
            });
            for (auto const& c : at) mark[c.i] = 1;
            return settle(o, out, all, 1e300);
        }
        // Puts it back in where it is now. `before`: where lift() took it from.
        void drop(int n, Cells const& at, Cells const& before) {
            looks[n] = {objects[n].color, objects[n].z};
            int const set = objects[n].set, z = objects[n].z;
            // Goes on from what is above, wherever that is known.
            auto rest = [&](size_t i, bool known) {
                if (!known) return freshAt(i);
                Vec sum = shown[i];
                float left = gap[i];
                if (left > .004f) down(stacks[i], countUpTo(stacks[i], z), sum, left);
                if (left <= .004f) left = 0;
                shown[i] = sum, gap[i] = left, error[i] = off(i, sum, left);
            };
            spread(set, at, [&](size_t, size_t i, Cell const& c) { putAt(i, n, c.a), rest(i, mark[c.i] == 1); });
            for (auto const& c : at) mark[c.i] = 2;
            spread(set, before, [&](size_t, size_t i, Cell const& c) { if (mark[c.i] == 1) rest(i, true); });
            for (auto const& c : at) mark[c.i] = 0;
            for (auto const& c : before) mark[c.i] = 0;
        }
        size_t countUpTo(Small<Layer, 2> const& stack, int z) const {
            size_t n = stack.size();
            for (Layer const* list = stack.begin(); n > 0 && looks[list[n - 1].n].z > z;) n--;
            return n;
        }
        // Only gives object n its best color where it is. Mostly that is the one it has.
        void recolor(int n, Cells const& at, std::vector<Part>& parts) {
            auto& o = objects[n];
            size_t const all = at.size() * seenIn[o.set].size();
            if (parts.size() < all) parts.resize(all + all / 2);
            Part* const out = parts.data();
            spread(o.set, at, [&](size_t k, size_t i, Cell const& c) {
                auto const& stack = stacks[i];
                Vec sum{};
                float left = 1;
                size_t const below = above(stack, o.z + 1, sum, left);
                // The next one is the object itself, unless it cannot be seen.
                out[k] = partOf(i, c.a, sum, left, below ? below - 1 : 0);
            });
            double num[3] = {}, den = 0;
            for (size_t k = 0; k < all; k++) {
                Part const& p = out[k];
                if (p.mine < 0) continue;
                for (int q = 0; q < 3; q++) num[q] += p.mine * p.rest[q];
                den += p.mine * p.mine;
            }
            if (den <= 1e-6) return;
            Vec const color = clamped({static_cast<float>(num[0] / den), static_cast<float>(num[1] / den), static_cast<float>(num[2] / den)});
            if (color == o.color) return;
            o.color = looks[n].color = color;
            fresh(o.set, at);
        }
        // What would be lost without it.
        double loss(int n, Cells& at) const {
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
        std::vector<std::vector<int>> bins;  // for each frame, as most objects of a movie are only there in a few
        std::vector<std::array<float, 2>> turns;

        Mender(Fit const& f, std::vector<Object>& o) : fit(f), objects(o), across(f.w / kBin + 1), down(f.h / kBin + 1), bins(static_cast<size_t>(across) * down * fit.frames) {
            for (int k = 0; k < static_cast<int>(objects.size()); k++) {
                auto const& p = objects[k];
                float const c = std::cos(p.turn), s = std::sin(p.turn), rx = std::abs(c) * p.w + std::abs(s) * p.h + kRoom, ry = std::abs(s) * p.w + std::abs(c) * p.h + kRoom;
                turns.push_back({c, s});
                auto bin = [](float v, int most) { return std::clamp(static_cast<int>(v / kBin), 0, most - 1); };
                for (int y = bin(p.y - ry, down); y <= bin(p.y + ry, down); y++) {
                    for (int x = bin(p.x - rx, across); x <= bin(p.x + rx, across); x++) {
                        for (int frame : fit.seenIn[p.set]) bins[(static_cast<size_t>(frame) * down + y) * across + x].push_back(k);
                    }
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
            auto const& bin = bins[(static_cast<size_t>(frame) * down + cy / kBin) * across + cx / kBin];
            for (size_t n = bin.size(); n-- > 0 && left > .004f;) {
                int const k = bin[n];
                auto const& p = objects[k];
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
                    Cells at;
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
        Cells at;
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
        int const m = fit.margin * zoom, w = fine.w - 2 * m, h = fine.h - 2 * m;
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
        fit.w = iw + 2 * fit.margin, fit.h = ih + 2 * fit.margin, fit.area = static_cast<size_t>(fit.w) * fit.h;
        all = fit.area * fit.frames, count = 0;
        fit.want.assign(all, {}), fit.solid.assign(all, 0), fit.shown.assign(all, {}), fit.gap.assign(all, 1.f), fit.error.assign(all, 0.f);
        fit.stacks.clear(), fit.stacks.resize(all), fit.mark.assign(fit.area, 0);
        std::vector<size_t> solid(fit.frames);
        parallel(fit.frames, [&](int f) {
            for (int i = 0; i < iw * ih; i++) {
                auto p = &images[pictureOf[f]].rgba[i * 4ull];
                if (p[3] < 128) continue;
                size_t const at = f * fit.area + static_cast<size_t>(i / iw + fit.margin) * fit.w + i % iw + fit.margin;
                fit.solid[at] = 1, fit.want[at] = toSpace(Color{p[0], p[1], p[2]}), solid[f]++;
            }
        });
        for (size_t s : solid) count += s;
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
        o.x += fit.margin, o.y += fit.margin;
        fit.objects.push_back(o);
    }
    int n = static_cast<int>(fit.objects.size());
    int top = n;
    auto putAll = [&] {
        // Those further down come first, so that each one goes on top.
        std::vector<int> order(n);
        for (int k = 0; k < n; k++) order[k] = k;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return fit.objects[a].z < fit.objects[b].z; });
        for (int k : order) {
            auto& o = fit.objects[k];
            if (o.turn != 0) {
                // Those on the edge reach out by a corner. As everywhere, only so far that it fits.
                float const c = std::abs(std::cos(o.turn)), s = std::abs(std::sin(o.turn)), rx = c * o.w + s * o.h, ry = s * o.w + c * o.h;
                float const over = std::max({0.f, rx - o.x, ry - o.y, o.x + rx - fit.w, o.y + ry - fit.h});
                if (over > 0) o.w = std::max(.5f, o.w - over), o.h = std::max(.5f, o.h - over);
            }
        }
        fit.looks.resize(n);
        std::vector<Cells> places(n);
        parallel(n, [&](int k) { fit.looks[k] = {fit.objects[k].color, fit.objects[k].z}, fit.cells(fit.objects[k], places[k]); });
        parallel(fit.frames, [&](int f) {
            for (int k : order) {
                auto const& in = fit.seenIn[fit.objects[k].set];
                if (!std::binary_search(in.begin(), in.end(), f)) continue;
                for (auto const& c : places[k]) fit.stacks[f * fit.area + c.i].push_back({k, c.a});
            }
            for (size_t i = f * fit.area; i < (f + 1) * fit.area; i++) fit.look(i, -1, fit.shown[i], fit.gap[i]), fit.error[i] = fit.off(i, fit.shown[i], fit.gap[i]);
        });
    };
    putAll();
    if (aim > 0 && n > aim) {
        // Too many: those that help least go. What is left makes up for them.
        std::vector<std::pair<double, int>> losses(n);
        parallel(n, [&](int k) {
            Cells at;
            losses[k] = {fit.loss(k, at), k};
        });
        std::sort(losses.begin(), losses.end());
        for (int i = aim; i < n; i++) fit.objects[losses[i - aim].second].z = -1;
        std::erase_if(fit.objects, [](Object const& o) { return o.z < 0; });
        n = static_cast<int>(fit.objects.size());
        look(frames), putAll();
    }
    else if (aim > n && fit.frames == 1) {
        // Too few: more start as specks that change nothing, so they are the first to be put where one more helps most.
        Rng rng(4321);
        Cells at;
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
        Cells at, next;
        std::vector<Part> parts;
    };
    float longest = static_cast<float>(std::max(fit.w, fit.h));
    auto isSmall = [&](Object const& o) { return std::max(o.w, o.h) * 2.9f + 8 < longest / 3; };
    // Tries changes of one object and keeps those that help.
    auto improve = [&](int k, int tries, Rng& rng, Room& room, std::array<float, 4> const& inside) {
        auto best = fit.objects[k];
        fit.cells(best, room.at);
        long long const deep = static_cast<long long>(fit.seenIn[best.set].size());
        long long spent = static_cast<long long>(room.at.size()) * deep * 3;
        if (tries < 1) {
            fit.recolor(k, room.at, room.parts);
            done += spent;
            return;
        }
        double now = fit.lift(k, best, room.at, room.parts);
        bool moved = false;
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
            if (double v = fit.value(p, room.next, false, room.parts, now - 1e-6); v < now - 1e-6) now = v, best = p, moved = true;
        }
        fit.objects[k] = best;
        if (moved) fit.cells(best, room.next);
        fit.drop(k, moved ? room.next : room.at, room.at);
        done += spent;
    };
    // Moves the bar on while a round is going on, which can take long with many frames. The first pass goes to `part`, the second on to 1.
    double const part = finer.empty() ? 1 : .6;
    bool second = false;
    auto report = [&] {
        // With many frames a round can take more than there should be. Then it goes slower and slower, but never stands still.
        double const spent = done / (second ? work * kFiner : work), share = spent < .7 ? spent : 1 - .3 * std::exp((.7 - spent) / .3);
        progress(second ? part + share * (1 - part) : share * part);
    };
    std::array<float, 4> const everywhere{-1e9f, -1e9f, 1e9f, 1e9f};
    uint32_t round = 0;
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
            Cells at;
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
                double now = fit.value(o, room.at, true, room.parts);
                long long const deep = static_cast<long long>(fit.seenIn[o.set].size());
                for (int t = 0; t < 60; t++) {
                    auto p = o;
                    fit.vary(p, rng, 6);
                    if (!fit.cells(p, room.next)) continue;
                    spent += static_cast<long long>(room.next.size()) * deep;
                    if (static_cast<long long>(room.next.size()) * deep > 60000) continue;
                    if (double v = fit.value(p, room.next, true, room.parts, now); v < now) now = v, o = p;
                }
                if (now < found[m].first) found[m] = {now, o};
            }
            done += spent, report();
        });
        std::sort(losses.begin(), losses.end());
        std::stable_sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        Room room;
        for (int m = 0, weak = 0; m < amount && weak < n; m++) {
            auto [gain, o] = found[m];
            if (gain >= 0) break;
            // Others may have come there in the meantime.
            fit.cells(o, room.next);
            gain = fit.value(o, room.next, true, room.parts);
            int const k = losses[weak].second;
            if (-gain < fit.loss(k, room.at) * 1.05 + 1e-3) continue;
            fit.take(k, room.at), fit.fresh(fit.objects[k].set, room.at);
            o.z = ++top;
            fit.value(o, room.next, true, room.parts);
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
                report();
            }
        });
        for (int k : large) {
            if (stopped()) return;
            auto const& o = fit.objects[k];
            double const cells = 4. * o.w * o.h * fit.seenIn[o.set].size();
            if (cells > 400000 && round % 8) continue;
            improve(k, static_cast<int>(std::clamp(60000 / cells, 0., 16.)), rng, room, everywhere);
            report();
        }
    };
    auto shownLast = std::chrono::steady_clock::now();
    auto pause = std::chrono::steady_clock::duration(std::chrono::milliseconds(50));
    size_t shownFrame = 0;
    auto show = [&] {
        auto const start = std::chrono::steady_clock::now();
        if (!live || start - shownLast < pause) return;
        auto objects = fit.objects;
        std::sort(objects.begin(), objects.end(), [](Object const& a, Object const& b) { return a.z < b.z; });
        // A movie runs along while it is made.
        live->show(iw, ih, paint(fit, objects, frameOf[shownFrame++ % frameOf.size()], 1), true);
        shownLast = std::chrono::steady_clock::now();
        pause = std::max<std::chrono::steady_clock::duration>(std::chrono::milliseconds(50), (shownLast - start) * 20);  // drawing it should not slow the rest down
    };
    if (live) live->step = "Fitting shapes";
    for (; done < work && round < 400 && !stopped(); round++) report(), step(true), show();
    if (stopped()) return;
    if (!finer.empty()) {
        // The same shapes over a larger picture.
        if (live) live->step = "Sharpening edges";
        float const kx = static_cast<float>(finer[0].width) / iw, ky = static_cast<float>(finer[0].height) / ih, k = std::sqrt(kx * ky);
        // Those at the edge reach into the room around the picture. Without as much of it as before they would not fit and be gone.
        int const before = fit.margin;
        fit.margin = static_cast<int>(std::ceil(before * std::max({kx, ky, k}))) + 2;
        look(finer);
        for (auto& o : fit.objects) o.x = (o.x - before) * kx + fit.margin, o.y = (o.y - before) * ky + fit.margin, o.w *= k, o.h *= k;
        fit.thinnest *= k, fx *= kx, fy *= ky;
        longest = static_cast<float>(std::max(fit.w, fit.h));
        putAll();
        done = 0, second = true;
        double const more = work * kFiner;
        for (uint32_t const end = round + 400; done < more && round < end && !stopped(); round++) report(), step(false), show();
        if (stopped()) return;
    }

    // Whatever does not help at all is left out. Colors become what the game can store.
    {
        std::vector<double> losses(n);
        parallel(n, [&](int k) {
            Cells at;
            losses[k] = fit.loss(k, at);
        });
        Room room;
        bool any = false;
        for (int k = 0; k < n; k++) {
            // Without another one that lay there, it may be needed after all.
            if (losses[k] > 1e-3 && !any) continue;
            if (fit.loss(k, room.at) > 1e-3) continue;
            any = true;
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

    Cells at;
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
    if (live) live->step = "Closing gaps";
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
        s.x = (o.x - fit.margin) / fx, s.y = (o.y - fit.margin) / fy;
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

float offFrom(Result const& result, Image const& original, size_t frame) {
    auto const image = shrink(original, 800);
    constexpr int kFine = 2;  // looks at four places in each pixel, so edges count for as much as they cover
    int const w = image.width * kFine, h = image.height * kFine;
    double const sx = static_cast<double>(w) / result.width, sy = static_cast<double>(h) / result.height;
    std::vector<double> sums(image.height), counts(image.height);
    // Which shapes reach into a row of pixels, from the bottom up.
    std::vector<std::vector<int>> rows(image.height);
    std::vector<std::array<double, 2>> turns;
    std::vector<Vec> colors;
    for (int n = 0; n < static_cast<int>(result.shapes.size()); n++) {
        auto const& s = result.shapes[n];
        double const turn = s.turn / 180 * 3.14159265358979, c = std::cos(turn), sn = std::sin(turn), reach = std::abs(sn) * s.w / 2 + std::abs(c) * s.h / 2;
        turns.push_back({c, sn}), colors.push_back(toSpace(colorOf(s.tone)));
        if (!result.sets.empty() && !result.sets[s.set][frame]) continue;
        int const top = std::max(0, static_cast<int>((s.y - reach) * sy / kFine)), end = std::min(image.height - 1, static_cast<int>((s.y + reach) * sy / kFine));
        for (int y = top; y <= end; y++) rows[y].push_back(n);
    }
    std::vector<Vec> tones;
    for (auto const& c : result.palette) tones.push_back(toSpace(c));
    parallel(image.height, [&](int row) {
        std::vector<Vec> color(static_cast<size_t>(w) * kFine);
        std::vector<float> left(color.size(), 1.f);
        for (int k = 0; k < kFine; k++) {
            double const y = (row * kFine + k + .5) / sy;
            if (result.shapes.empty()) {
                auto const line = &result.pictures[frame][std::min<size_t>(result.height - 1, static_cast<size_t>(y)) * result.width];
                for (int x = 0; x < w; x++) {
                    if (int const i = line[std::min(result.width - 1, static_cast<int>((x + .5) / sx))]; i >= 0) color[static_cast<size_t>(k) * w + x] = tones[i], left[static_cast<size_t>(k) * w + x] = 0;
                }
                continue;
            }
            for (int n : rows[row]) {
                auto const& s = result.shapes[n];
                auto const [c, sn] = turns[n];
                double const reach = std::abs(c) * s.w / 2 + std::abs(sn) * s.h / 2, dy = y - s.y;
                int const from = std::max(0, static_cast<int>((s.x - reach) * sx)), to = std::min(w - 1, static_cast<int>((s.x + reach) * sx));
                for (int x = from; x <= to; x++) {
                    double const dx = (x + .5) / sx - s.x, u = (dx * c + dy * sn) / s.w * 2, v = (dy * c - dx * sn) / s.h * 2;
                    if (u <= -1 || v <= -1 || u >= 1 || v >= 1) continue;
                    float const a = fadeOf(s.kind, static_cast<float>(u + 1) / 2, static_cast<float>(v + 1) / 2);
                    size_t const at = static_cast<size_t>(k) * w + x;
                    for (int q = 0; q < 3; q++) color[at][q] += (colors[n][q] - color[at][q]) * a;
                    left[at] *= 1 - a;
                }
            }
        }
        for (int x = 0; x < image.width; x++) {
            Vec c{};
            float open = 0;
            for (int k = 0; k < kFine * kFine; k++) {
                size_t const at = static_cast<size_t>(k / kFine) * w + x * kFine + k % kFine;
                for (int q = 0; q < 3; q++) c[q] += color[at][q] / (kFine * kFine);
                open += left[at] / (kFine * kFine);
            }
            auto p = &image.rgba[(static_cast<size_t>(row) * image.width + x) * 4];
            if (p[3] < 128) {
                if (open < .99f) sums[row] += kHole * (1 - open), counts[row]++;
                continue;
            }
            auto const want = toSpace(Color{p[0], p[1], p[2]});
            double off = kHole * open;
            for (int q = 0; q < 3; q++) off += (want[q] * (1 - open) - c[q]) * (want[q] * (1 - open) - c[q]);
            sums[row] += off, counts[row]++;
        }
    });
    double sum = 0, count = 0;
    for (int y = 0; y < image.height; y++) sum += sums[y], count += counts[y];
    return static_cast<float>(std::sqrt(sum / std::max(1., count)));
}
}