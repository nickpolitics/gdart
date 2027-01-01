#include "Converter.hpp"
#include "PixelArt.hpp"
#include "Shapes.hpp"
#include "Work.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <span>
#include <unordered_map>

namespace pix {
namespace {
    // A stretch of the progress bar that one step of the work fills. Never moves the bar back.
    struct Meter {
        std::atomic<float>* bar = nullptr;
        float from = 0, to = 1;

        void set(double share) const {
            if (!bar) return;
            float value = from + (to - from) * static_cast<float>(std::clamp(share, 0., 1.)), now = bar->load();
            while (now < value && !bar->compare_exchange_weak(now, value)) {}
        }
        bool stopped() const { return bar && bar->load() >= kStop; }
        Meter part(double a, double b) const {
            return {bar, from + (to - from) * static_cast<float>(a), from + (to - from) * static_cast<float>(b)};
        }
    };

    // Adds up what several threads get done.
    struct Tally {
        Meter meter;
        double total = 1;
        std::atomic<double> done = 0;
        void add(double amount) { meter.set((done += amount) / total); }
    };

    // Runs action(0) to action(count - 1) on the threads of this conversion.
    template <class Action>
    void parallel(int count, Action&& action, Meter meter = {}) {
        Tally tally{meter, static_cast<double>(count)};
        auto one = [&](int i) { action(i), tally.add(1); };
        if (auto crew = Crew::current()) crew->run(count, one);
        else Crew().run(count, one);
    }

    struct Lab {
        float l = 0, a = 0, b = 0;
    };

    float distance(Lab const& p, Lab const& q) {
        float l = p.l - q.l, a = p.a - q.a, b = p.b - q.b;
        return l * l + a * a + b * b;
    }

    std::array<float, 256> const& linearTable() {
        static auto const table = [] {
            std::array<float, 256> t{};
            for (int i = 0; i < 256; i++) {
                float c = i / 255.f;
                t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
            }
            return t;
        }();
        return table;
    }

    uint8_t encodeSlowly(float c) {
        c = std::clamp(c, 0.f, 1.f);
        c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
        return static_cast<uint8_t>(std::lround(c * 255.f));
    }

    // The same, looked up. It never goes down, so where each of the 256 results begins says all there is.
    uint8_t encode(float c) {
        struct Table {
            std::array<float, 257> from{};
            std::array<uint8_t, 4097> start{};
            Table() {
                for (int n = 1; n < 256; n++) {
                    uint32_t low = 0, high = std::bit_cast<uint32_t>(1.f);  // floats from 0 up are in the order of their bits
                    while (high - low > 1) {
                        uint32_t const middle = low + (high - low) / 2;
                        (encodeSlowly(std::bit_cast<float>(middle)) >= n ? high : low) = middle;
                    }
                    from[n] = std::bit_cast<float>(high);
                }
                from[256] = 9;
                for (int n = 0; n <= 4096; n++) start[n] = encodeSlowly(n / 4096.f);
            }
        };
        static Table const table;
        if (!(c > 0)) return 0;
        if (c >= 1) return 255;
        int n = table.start[static_cast<int>(c * 4096)];
        while (c >= table.from[n + 1]) n++;
        return static_cast<uint8_t>(n);
    }

    // OKLab: equal distances look about equally different.
    Lab toLabSlowly(Color c) {
        auto const& t = linearTable();
        float r = t[c.r], g = t[c.g], b = t[c.b];
        float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
        float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
        float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
        return {
            0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
        };
    }

    // Most colors come again and again, so the latest ones are remembered.
    Lab toLab(Color c) {
        struct Known {
            uint32_t color = ~0u;
            Lab lab;
        };
        thread_local std::array<Known, 4096> latest;
        uint32_t const color = c.r | c.g << 8 | c.b << 16;
        auto& known = latest[color * 2654435761u >> 20];
        if (known.color != color) known.lab = toLabSlowly(c), known.color = color;
        return known.lab;
    }

    Color fromLab(Lab const& c) {
        float l = c.l + 0.3963377774f * c.a + 0.2158037573f * c.b;
        float m = c.l - 0.1055613458f * c.a - 0.0638541728f * c.b;
        float s = c.l - 0.0894841775f * c.a - 1.2914855480f * c.b;
        l = l * l * l, m = m * m * m, s = s * s * s;
        return {
            encode(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s),
            encode(-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s),
            encode(-0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s),
        };
    }

    Color fromHsv(Hsv c);

    constexpr int kLeastSimplify = 1, kMostObjects = 80000;

    Hsv toHsv(Color c) {
        float r = c.r / 255.f, g = c.g / 255.f, b = c.b / 255.f;
        float high = std::max({r, g, b}), low = std::min({r, g, b}), d = high - low, h = 0;
        if (d > 0) {
            if (high == r) h = std::fmod((g - b) / d, 6.f);
            else if (high == g) h = (b - r) / d + 2;
            else h = (r - g) / d + 4;
        }
        int hue = static_cast<int>(std::lround(h * 60));
        Hsv const start{hue, static_cast<int>(std::lround(high > 0 ? d / high * 100 : 0)), static_cast<int>(std::lround(high * 100))};
        // Rounding all three on their own is not always the closest that the game can show.
        Hsv best = start;
        int least = 1 << 30;
        for (int n = 0; n < 27; n++) {
            Hsv t;
            t.h = start.h + (n % 3 == 1 ? 1 : n % 3 == 2 ? -1 : 0);
            t.s = start.s + (n / 3 % 3 == 1 ? 1 : n / 3 % 3 == 2 ? -1 : 0), t.v = start.v + (n / 9 == 1 ? 1 : n / 9 == 2 ? -1 : 0);
            if (t.s < 0 || t.s > 100 || t.v < 0 || t.v > 100) continue;
            if (t.h > 180) t.h -= 360;  // the game's range is -180 to 180
            if (t.h < -180) t.h += 360;
            auto have = fromHsv(t);
            int const r1 = have.r - c.r, g1 = have.g - c.g, b1 = have.b - c.b, off = r1 * r1 + g1 * g1 + b1 * b1;
            if (off < least) least = off, best = t;
        }
        return best;
    }

    Color fromHsv(Hsv c) {
        float h = static_cast<float>((c.h + 360) % 360) / 60, s = c.s / 100.f, v = c.v / 100.f;
        int i = static_cast<int>(h) % 6;
        float f = h - std::floor(h), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
        float rgb[6][3] = {{v, t, p}, {q, v, p}, {p, v, t}, {p, q, v}, {t, p, v}, {v, p, q}};
        auto byte = [](float x) { return static_cast<uint8_t>(std::lround(x * 255)); };
        return {byte(rgb[i][0]), byte(rgb[i][1]), byte(rgb[i][2])};
    }

    uint32_t pixelAt(Image const& image, int x, int y) {
        auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
        if (p[3] == 0) return 0;
        return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
    }

    // Pixel art that was saved enlarged: finds how many times, so it can be read back exactly.
    int pixelArtScale(Image const& image) {
        int scale = 0;
        for (int y = 0; y < image.height; y++) {
            for (int x = 1; x < image.width; x++) {
                if (pixelAt(image, x, y) != pixelAt(image, x - 1, y)) scale = std::gcd(scale, x);
            }
            if (scale == 1) return 1;
        }
        for (int x = 0; x < image.width; x++) {
            for (int y = 1; y < image.height; y++) {
                if (pixelAt(image, x, y) != pixelAt(image, x, y - 1)) scale = std::gcd(scale, y);
            }
            if (scale == 1) return 1;
        }
        scale = std::gcd(scale, std::gcd(image.width, image.height));
        return std::max(1, scale);
    }

    // Calls action(y) for every row, on several threads if there is much to do in each of them.
    template <class Action>
    void eachRow(int height, size_t work, Action&& action) {
        int const parts = static_cast<int>(std::min<size_t>(height, work / 100000));
        if (parts < 2 || !Crew::current()) {
            for (int y = 0; y < height; y++) action(y);
            return;
        }
        Crew::current()->run(parts, [&](int part) {
            for (int y = static_cast<int>(static_cast<int64_t>(height) * part / parts); y < static_cast<int64_t>(height) * (part + 1) / parts; y++) action(y);
        });
    }

    // Averages the area each new pixel covers, in linear light, so nothing gets dark fringes.
    Image resample(Image const& image, int width, int height) {
        if (width == image.width && height == image.height) return image;
        auto const& table = linearTable();
        struct Span {
            int first;
            std::vector<float> weights;
        };
        auto spans = [](int from, int to) {
            std::vector<Span> out(to);
            double ratio = static_cast<double>(from) / to;
            for (int i = 0; i < to; i++) {
                double a = i * ratio, b = (i + 1) * ratio;
                int first = std::min(static_cast<int>(a), from - 1), last = std::clamp(static_cast<int>(std::ceil(b)), first + 1, from);
                out[i].first = first;
                for (int n = first; n < last; n++) {
                    out[i].weights.push_back(static_cast<float>(std::max(0.0, std::min(b, n + 1.0) - std::max(a, static_cast<double>(n)))));
                }
            }
            return out;
        };
        auto across = spans(image.width, width), down = spans(image.height, height);
        std::vector<float> rows(static_cast<size_t>(width) * image.height * 4);
        eachRow(image.height, static_cast<size_t>(image.width) * image.height, [&](int y) {
            for (int x = 0; x < width; x++) {
                float sum[4] = {}, total = 0;
                for (size_t n = 0; n < across[x].weights.size(); n++) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + across[x].first + n) * 4];
                    float w = across[x].weights[n], alpha = p[3] / 255.f * w;
                    for (int c = 0; c < 3; c++) sum[c] += table[p[c]] * alpha;
                    sum[3] += alpha;
                    total += w;
                }
                for (int c = 0; c < 4; c++) rows[(static_cast<size_t>(y) * width + x) * 4 + c] = total > 0 ? sum[c] / total : 0;
            }
        });
        Image out{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 4)};
        eachRow(height, static_cast<size_t>(width) * image.height, [&](int y) {
            for (int x = 0; x < width; x++) {
                float sum[4] = {}, total = 0;
                for (size_t n = 0; n < down[y].weights.size(); n++) {
                    auto p = &rows[((down[y].first + n) * width + x) * 4];
                    float w = down[y].weights[n];
                    for (int c = 0; c < 4; c++) sum[c] += p[c] * w;
                    total += w;
                }
                auto p = &out.rgba[(static_cast<size_t>(y) * width + x) * 4];
                float alpha = total > 0 ? sum[3] / total : 0;
                for (int c = 0; c < 3; c++) p[c] = sum[3] > 0 ? encode(sum[c] / sum[3]) : 0;
                p[3] = static_cast<uint8_t>(std::lround(std::clamp(alpha, 0.f, 1.f) * 255));
            }
        });
        return out;
    }

    constexpr float kBackground = 0.03f;  // how far a background color may be off at most
    constexpr float kClean = 0.009f;      // and when the background is one exact color, so a white shirt on white stays
    constexpr float kFringe = 0.09f;      // specks this close to the background are leftovers of it

    // How far a color is from the background. Next to black, OKLab makes a lot out of differences nobody can see.
    float awayFrom(Color c, Color back) {
        float r = (c.r - back.r) / 255.f, g = (c.g - back.g) / 255.f, b = (c.b - back.b) / 255.f;
        return std::min(std::sqrt(distance(toLab(c), toLab(back))), std::sqrt((r * r + g * g + b * b) / 3));
    }

    // Colors closer than `least` become the more common one of them. Shades of a color may differ more than colors do.
    void joinColors(std::vector<Image>& images, float least) {
        std::map<uint32_t, size_t> amounts;
        auto key = [](uint8_t const* p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16); };
        for (auto const& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                if (image.rgba[i + 3] >= 128) amounts[key(&image.rgba[i])]++;
            }
        }
        struct Tone {
            uint32_t color;
            size_t count;
            Lab lab;
        };
        auto distance = [](Lab p, Lab q) {
            p.a *= 2.2f, p.b *= 2.2f, q.a *= 2.2f, q.b *= 2.2f;
            return pix::distance(p, q);
        };
        std::vector<Tone> tones, kept;
        for (auto [c, n] : amounts) tones.push_back({c, n, toLab({static_cast<uint8_t>(c), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c >> 16)})});
        std::stable_sort(tones.begin(), tones.end(), [](Tone const& a, Tone const& b) { return a.count > b.count; });
        std::map<uint32_t, uint32_t> becomes;
        for (auto const& t : tones) {
            auto best = std::min_element(kept.begin(), kept.end(), [&](Tone const& a, Tone const& b) { return distance(a.lab, t.lab) < distance(b.lab, t.lab); });
            bool const own = best == kept.end() || distance(best->lab, t.lab) > least * least;
            becomes[t.color] = own ? t.color : best->color;
            if (own) kept.push_back(t);
        }
        for (auto& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                auto p = &image.rgba[i];
                if (p[3] < 128) continue;
                uint32_t c = becomes[key(p)];
                p[0] = static_cast<uint8_t>(c), p[1] = static_cast<uint8_t>(c >> 8), p[2] = static_cast<uint8_t>(c >> 16);
            }
        }
    }

    // Cuts off flat frames around the picture, such as a thin line along the edge, that would be taken for the background.
    // Only thin ones or ones that hardly differ from what is inside: a square logo on white has to stay.
    void cutFrames(std::vector<Image>& images) {
        int left = 0, top = 0, right = images[0].width, bottom = images[0].height;  // what is left, without the last ones
        int const longest = std::max(right, bottom);
        constexpr float kSame = .012f;
        // The color that nearly all of the edge of a part has in all frames.
        auto edge = [&](int x1, int y1, int x2, int y2, Lab& color) {
            std::vector<Lab> all;
            for (auto const& image : images) {
                auto add = [&](int x, int y) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                    all.push_back(p[3] < 128 ? Lab{9, 9, 9} : toLab({p[0], p[1], p[2]}));
                };
                for (int x = x1; x < x2; x++) add(x, y1), add(x, y2 - 1);
                for (int y = y1; y < y2; y++) add(x1, y), add(x2 - 1, y);
            }
            for (size_t n = 0; n < 8; n++) {
                color = all[n * all.size() / 8];
                size_t same = std::count_if(all.begin(), all.end(), [&](Lab const& c) { return distance(c, color) < kSame * kSame; });
                if (color.l < 2 && same * 100 >= all.size() * 97) return true;
            }
            return false;
        };
        for (int round = 0; round < 4; round++) {
            Lab outer, inner;
            if (!edge(left, top, right, bottom, outer)) break;
            auto plain = [&](int x1, int y1, int x2, int y2) {
                size_t other = 0, all = 0;
                for (auto const& image : images) {
                    for (int y = y1; y < y2; y++) {
                        for (int x = x1; x < x2; x++, all++) {
                            auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                            other += p[3] < 128 || distance(toLab({p[0], p[1], p[2]}), outer) >= kSame * kSame;
                        }
                    }
                }
                return other * 50 <= all;
            };
            int x1 = left, y1 = top, x2 = right, y2 = bottom;
            while (y2 - y1 > 8 && plain(x1, y1, x2, y1 + 1)) y1++;
            while (y2 - y1 > 8 && plain(x1, y2 - 1, x2, y2)) y2--;
            while (x2 - x1 > 8 && plain(x1, y1, x1 + 1, y2)) x1++;
            while (x2 - x1 > 8 && plain(x2 - 1, y1, x2, y2)) x2--;
            // Blur between the two belongs to neither.
            int const blur = std::max(1, longest / 200);
            if (x1 == left || y1 == top || x2 == right || y2 == bottom || x2 - x1 <= 8 + 2 * blur || y2 - y1 <= 8 + 2 * blur) break;
            int const thick = std::max({x1 - left, y1 - top, right - x2, bottom - y2});
            x1 += blur, y1 += blur, x2 -= blur, y2 -= blur;
            if (!edge(x1, y1, x2, y2, inner)) break;
            if (thick * 33 > longest && distance(outer, inner) > .08f * .08f) break;
            left = x1, top = y1, right = x2, bottom = y2;
        }
        if (!left && !top && right == images[0].width && bottom == images[0].height) return;
        for (auto& image : images) {
            Image part{right - left, bottom - top, {}};
            for (int y = top; y < bottom; y++) {
                auto row = image.rgba.begin() + (static_cast<ptrdiff_t>(y) * image.width + left) * 4;
                part.rgba.insert(part.rgba.end(), row, row + static_cast<ptrdiff_t>(part.width) * 4);
            }
            image = std::move(part);
        }
    }

    // Clears what is connected to the border and close to the most common border color of all frames.
    // `clearGaps` also clears areas of that color that are closed in. `soft` repairs the blurred edges.
    void removeBackground(std::vector<Image>& images, bool clearGaps, bool soft) {
        int w = images[0].width, h = images[0].height;
        size_t const area = static_cast<size_t>(w) * h;
        std::vector<int> border;
        for (int x = 0; x < w; x++) border.insert(border.end(), {x, (h - 1) * w + x});
        for (int y = 0; y < h; y++) border.insert(border.end(), {y * w, y * w + w - 1});
        auto colorOf = [](Image const& image, int i) { return Color{image.rgba[i * 4ull], image.rgba[i * 4ull + 1], image.rgba[i * 4ull + 2]}; };
        struct Bin {
            int count = 0;
            Color example;
        };
        std::map<int, Bin> bins;  // by coarse color
        for (auto const& image : images) {
            for (int i : border) {
                if (image.rgba[i * 4ull + 3] < 128) continue;
                auto c = colorOf(image, i);
                auto& bin = bins[(c.r >> 4) << 8 | (c.g >> 4) << 4 | c.b >> 4];
                if (!bin.count++) bin.example = c;
            }
        }
        if (bins.empty()) return;  // already transparent all around
        auto common = std::max_element(bins.begin(), bins.end(), [](auto const& a, auto const& b) { return a.second.count < b.second.count; });
        auto target = toLab(common->second.example);
        // How clean the background is decides how strict to be.
        std::vector<Color> close;
        for (auto const& image : images) {
            for (int i : border) {
                if (image.rgba[i * 4ull + 3] < 128) continue;
                if (auto c = colorOf(image, i); awayFrom(c, common->second.example) < kBackground) close.push_back(c);
            }
        }
        double sum[3] = {};
        for (auto const& c : close) sum[0] += c.r, sum[1] += c.g, sum[2] += c.b;
        auto part = [&](int n) { return static_cast<uint8_t>(std::lround(sum[n] / close.size())); };
        Color const back{part(0), part(1), part(2)};
        target = toLab(back);
        std::vector<float> off;
        for (auto const& c : close) off.push_back(awayFrom(c, back));
        std::nth_element(off.begin(), off.begin() + off.size() * 95 / 100, off.end());
        float strict = std::clamp(off[off.size() * 95 / 100] * 1.5f, kClean, kBackground);
        // On black, up to about 12 of 255 looks like black.
        bool const dark = std::max({back.r, back.g, back.b}) < 24;
        if (dark) strict = .048f;
        float const loose = std::max(strict, kBackground);


        parallel(static_cast<int>(images.size()), [&](int f) {
            auto& image = images[f];
            // A movie already uses the PC for several frames at once.
            auto rows = [&](auto&& action) {
                if (images.size() == 1) return parallel(h, action);
                for (int y = 0; y < h; y++) action(y);
            };
            std::vector<float> away(area);  // from the background color, 0 where it is transparent
            rows([&](int y) {
                for (int i = y * w; i < (y + 1) * w; i++) away[i] = image.rgba[i * 4ull + 3] < 16 ? 0 : awayFrom(colorOf(image, i), back);
            });
            std::vector<char> clear(area);
            std::vector<int> open;
            auto around = [&](int i, auto&& visit) {
                int x = i % w, y = i / w;
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            };
            auto visit = [&](int i) {
                if (!clear[i] && away[i] <= strict) clear[i] = 1, open.push_back(i);
            };
            for (int i : border) visit(i);
            while (!open.empty()) {
                int i = open.back();
                open.pop_back();
                around(i, visit);
            }

            // Connected areas of what `belongs` accepts. `decide` gets each one and whether it touches cleared pixels.
            auto areas = [&](auto&& belongs, auto&& decide) {
                std::vector<char> known(area);
                std::vector<int> part;
                for (int start = 0; start < static_cast<int>(area); start++) {
                    if (known[start] || clear[start] || !belongs(start)) continue;
                    part.assign(1, start);
                    known[start] = 1;
                    bool touches = false;
                    for (size_t n = 0; n < part.size(); n++) {
                        around(part[n], [&](int next) {
                            if (clear[next]) touches = true;
                            else if (!known[next] && belongs(next)) known[next] = 1, part.push_back(next);
                        });
                    }
                    if (decide(part, touches)) {
                        for (int i : part) clear[i] = 1;
                    }
                }
            };
            // Gaps the background cannot be reached through. Small ones may be eyes or teeth and stay.
            float const enclosed = dark ? strict : std::min(strict, .018f);
            if (clearGaps) {
                areas([&](int i) { return away[i] <= enclosed; }, [&](std::vector<int> const& part, bool) { return part.size() >= std::max<size_t>(12, area / (images.size() > 1 ? 400 : 700)); });
            }
            // Compression leaves specks around everything. A large area, such as a shirt, is no speck.
            areas([&](int i) { return away[i] <= loose; }, [&](std::vector<int> const& part, bool touches) { return touches && part.size() < std::max<size_t>(4, area / 800); });
            // Loose crumbs that are too small to be seen as anything.
            areas([](int) { return true; }, [&](std::vector<int> const& part, bool) {
                if (part.size() < area / 6000) return true;
                int low = h, high = 0;  // tiny writing, such as a signature
                for (int i : part) low = std::min(low, i / w), high = std::max(high, i / w);
                if (part.size() < area / 1500 && high - low < std::max(w, h) / 60) return true;
                return part.size() < area / 2000 && std::all_of(part.begin(), part.end(), [&](int i) { return away[i] < kFringe; });
            });

            // Edges are a mix of the background and what is next to it. Finds that color further in and how much of it there is,
            // or a light seam would stay around everything.
            if (soft) {
                constexpr int kDeep = 3;
                auto const before = image.rgba;
                auto labAt = [&](int i) { return toLab({before[i * 4ull], before[i * 4ull + 1], before[i * 4ull + 2]}); };
                rows([&](int y) {
                    for (int x = 0; x < w; x++) {
                        int i = y * w + x, best = kDeep * kDeep + 1, toX = 0, toY = 0;
                        if (clear[i]) continue;
                        for (int dy = -kDeep; dy <= kDeep; dy++) {
                            for (int dx = -kDeep; dx <= kDeep; dx++) {
                                int nx = x + dx, ny = y + dy, d = dx * dx + dy * dy;
                                if (d < best && nx >= 0 && ny >= 0 && nx < w && ny < h && clear[ny * w + nx]) best = d, toX = dx, toY = dy;
                            }
                        }
                        if (best > kDeep * kDeep) continue;
                        // Straight away from the background, as long as the color keeps moving away from it as well.
                        float length = std::sqrt(static_cast<float>(best));
                        int inner = i;
                        for (int step = 1; step <= 4; step++) {
                            int nx = x - static_cast<int>(std::lround(toX / length * step)), ny = y - static_cast<int>(std::lround(toY / length * step));
                            if (nx < 0 || ny < 0 || nx >= w || ny >= h || clear[ny * w + nx] || away[ny * w + nx] < away[inner] + .02f) break;
                            inner = ny * w + nx;
                        }
                        if (inner == i) continue;
                        auto own = labAt(i), full = labAt(inner);
                        float l = full.l - target.l, a = full.a - target.a, b = full.b - target.b, whole = l * l + a * a + b * b;
                        float share = std::clamp(((own.l - target.l) * l + (own.a - target.a) * a + (own.b - target.b) * b) / whole, 0.f, 1.f);
                        Lab mix{target.l + l * share, target.a + a * share, target.b + b * share};
                        if (distance(mix, own) > .06f * .06f) continue;  // a color of its own, not a mix
                        for (int c = 0; c < 3; c++) image.rgba[i * 4ull + c] = before[inner * 4ull + c];
                        image.rgba[i * 4ull + 3] = static_cast<uint8_t>(std::lround(before[i * 4ull + 3] * share));
                    }
                });
            }
            for (size_t i = 0; i < area; i++) {
                if (clear[i]) image.rgba[i * 4ull + 3] = 0;
            }
        });
    }

    // Sorts whole numbers from 0 up. Much faster than comparing them if there are many. The lowest `sorted` bits are in order already.
    template <class T>
    void sortNumbers(std::vector<T>& list, std::vector<T>& room, T most, int sorted = 0) {
        if (list.size() < 512) return std::sort(list.begin(), list.end());
        room.resize(list.size());
        for (int shift = sorted; shift < static_cast<int>(sizeof(T) * 8) && most >> shift; shift += 11) {
            std::array<uint32_t, 2048> at{};
            for (T v : list) at[v >> shift & 2047]++;
            uint32_t sum = 0;
            for (uint32_t& n : at) sum += std::exchange(n, sum);
            for (T v : list) room[at[v >> shift & 2047]++] = v;
            std::swap(list, room);
        }
    }

    // A palette in a form that finds the closest color quickly.
    struct Closest {
        std::array<float, kMostColors> l, a, b;
        size_t count;
        explicit Closest(std::vector<Lab> const& palette) : count(palette.size()) {
            for (size_t n = 0; n < count; n++) l[n] = palette[n].l, a[n] = palette[n].a, b[n] = palette[n].b;
        }
        // The first one, if several are as close.
        size_t operator()(Lab const& c) const {
            std::array<float, kMostColors> away;
            for (size_t n = 0; n < count; n++) {
                float const x = c.l - l[n], y = c.a - a[n], z = c.b - b[n];
                away[n] = x * x + y * y + z * z;
            }
            size_t best = 0;
            for (size_t n = 1; n < count; n++) {
                if (away[n] < away[best]) best = n;
            }
            return best;
        }
    };

    std::vector<Lab> makePalette(Image const& image, int count) {
        std::vector<uint32_t> all, room;
        all.reserve(image.rgba.size() / 4);
        for (size_t i = 0; i < image.rgba.size(); i += 4) {
            if (image.rgba[i + 3] >= 128) all.push_back(image.rgba[i] | image.rgba[i + 1] << 8 | image.rgba[i + 2] << 16);
        }
        sortNumbers(all, room, 0xffffffu);
        std::vector<std::pair<uint32_t, float>> histogram;
        for (size_t i = 0, next = 0; i < all.size(); i = next) {
            while (next < all.size() && all[next] == all[i]) next++;
            histogram.push_back({all[i], static_cast<float>(next - i)});
        }
        struct Point {
            Lab color;
            float weight = 0;
        };
        std::vector<Point> points;
        for (auto [rgb, n] : histogram) {
            points.push_back({toLab({static_cast<uint8_t>(rgb), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb >> 16)}), n});
        }
        if (points.size() > 6000) {
            // Photos: count close colors together, which is much faster and looks the same.
            std::map<std::array<int, 3>, Point> bins;
            for (auto const& p : points) {
                auto& bin = bins[{static_cast<int>(p.color.l * 64), static_cast<int>(std::floor(p.color.a * 64)), static_cast<int>(std::floor(p.color.b * 64))}];
                float all = bin.weight + p.weight, part = p.weight / all;
                bin.color.l += (p.color.l - bin.color.l) * part;
                bin.color.a += (p.color.a - bin.color.a) * part;
                bin.color.b += (p.color.b - bin.color.b) * part;
                bin.weight = all;
            }
            points.clear();
            for (auto const& [key, p] : bins) points.push_back(p);
        }
        std::vector<Lab> palette;
        if (points.empty()) return palette;
        if (static_cast<int>(points.size()) <= count) {
            for (auto const& p : points) palette.push_back(p.color);
            return palette;
        }
        // Start at the most common color, then keep adding the worst represented one. No randomness: same image, same result.
        palette.push_back(std::max_element(points.begin(), points.end(), [](auto const& a, auto const& b) { return a.weight < b.weight; })->color);
        std::vector<float> away(points.size(), std::numeric_limits<float>::max());
        while (static_cast<int>(palette.size()) < count) {
            size_t worst = 0;
            float most = -1;
            for (size_t i = 0; i < points.size(); i++) {
                away[i] = std::min(away[i], distance(points[i].color, palette.back()));
                float score = away[i] * std::sqrt(points[i].weight);
                if (score > most) most = score, worst = i;
            }
            if (most <= 0) break;
            palette.push_back(points[worst].color);
        }
        for (int round = 0; round < 16; round++) {
            struct Sum {
                double l = 0, a = 0, b = 0, weight = 0;
            };
            std::vector<Sum> sums(palette.size());
            Closest const closest(palette);
            for (auto const& p : points) {
                auto& s = sums[closest(p.color)];
                s.l += p.color.l * p.weight, s.a += p.color.a * p.weight, s.b += p.color.b * p.weight, s.weight += p.weight;
            }
            float moved = 0;
            for (size_t n = 0; n < palette.size(); n++) {
                if (sums[n].weight <= 0) continue;
                Lab next{static_cast<float>(sums[n].l / sums[n].weight), static_cast<float>(sums[n].a / sums[n].weight), static_cast<float>(sums[n].b / sums[n].weight)};
                moved += distance(next, palette[n]);
                palette[n] = next;
            }
            if (moved < 1e-7f) break;
        }
        // The average of a group is muddied by blurred edges: black outlines turn gray and white turns dull.
        // Where most of a group is close to one color, that color is the true one.
        std::vector<std::vector<Point const*>> groups(palette.size());
        Closest const closest(palette);
        for (auto const& p : points) groups[closest(p.color)].push_back(&p);
        for (size_t n = 0; n < palette.size(); n++) {
            auto& group = groups[n];
            std::sort(group.begin(), group.end(), [](Point const* a, Point const* b) { return a->weight > b->weight; });
            constexpr float kClose = .035f * .035f;
            float whole = 0, most = 0;
            Lab center;
            for (auto p : group) whole += p->weight;
            for (size_t c = 0; c < std::min<size_t>(group.size(), 24); c++) {
                float weight = 0;
                Lab sum;
                for (auto p : group) {
                    if (distance(p->color, group[c]->color) > kClose) continue;
                    weight += p->weight;
                    sum.l += p->color.l * p->weight, sum.a += p->color.a * p->weight, sum.b += p->color.b * p->weight;
                }
                if (weight > most) most = weight, center = {sum.l / weight, sum.a / weight, sum.b / weight};
            }
            if (most > whole * .4f) palette[n] = center;
        }
        return palette;
    }

    // Some pixels of frames from all over the movie, for its palette.
    Image sampled(std::vector<Image> const& images, int step) {
        int const samples = std::min(static_cast<int>(images.size()), 32);
        Image out{0, 1, {}};
        for (int n = 0; n < samples; n++) {
            auto const& image = images[n * images.size() / samples];
            for (int y = n % step; y < image.height; y += step) {
                for (int x = n / step % step; x < image.width; x += step) {
                    auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                    out.rgba.insert(out.rgba.end(), p, p + 4);
                }
            }
        }
        out.width = static_cast<int>(out.rgba.size() / 4);
        return out;
    }

    // One pixel of every color there is, nothing if there are more than `most`.
    Image everyColor(std::vector<Image> const& images, int most) {
        std::set<uint32_t> known;
        Image out{0, 1, {}};
        for (auto const& image : images) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                auto p = &image.rgba[i];
                if (p[3] < 128 || !known.insert(p[0] | p[1] << 8 | p[2] << 16).second) continue;
                if (static_cast<int>(known.size()) > most) return {};
                out.rgba.insert(out.rgba.end(), p, p + 4);
            }
        }
        out.width = static_cast<int>(known.size());
        return out;
    }

    // One frame says little about the colors of a whole movie. Takes more until nearly all of it has one that is close.
    // `close` is how far a color may be off.
    int colorsNeeded(std::vector<Image> const& images, int least, int most, float close) {
        auto some = sampled(images, 4);
        for (int count = least; count < most; count += count < 32 ? 4 : 8) {
            auto palette = makePalette(some, count);
            size_t lost = 0, all = 0;
            for (size_t i = 0; i < some.rgba.size(); i += 4) {
                if (some.rgba[i + 3] < 128) continue;
                auto color = toLab({some.rgba[i], some.rgba[i + 1], some.rgba[i + 2]});
                all++;
                lost += std::none_of(palette.begin(), palette.end(), [&](Lab const& c) { return distance(c, color) < close * close; });
            }
            if (lost * 50 <= all) return count;
        }
        return std::max(least, most);
    }

    std::vector<int> assign(Image const& image, std::vector<Lab> const& palette) {
        std::vector<int> out(static_cast<size_t>(image.width) * image.height, -1);
        Closest const closest(palette);
        std::vector<std::pair<uint32_t, int>> latest(8192, {~0u, 0});
        for (size_t i = 0; i < out.size(); i++) {
            auto p = &image.rgba[i * 4];
            if (p[3] < 128) continue;
            uint32_t const rgb = p[0] | p[1] << 8 | p[2] << 16;
            auto& known = latest[rgb * 2654435761u >> 19];
            if (known.first != rgb) known = {rgb, static_cast<int>(closest(toLab({p[0], p[1], p[2]})))};
            out[i] = known.second;
        }
        return out;
    }

    struct Box {
        int x, y, w, h;
        bool turned = false;
    };

    // Where something is. Nothing if x2 is less than x1.
    struct Bounds {
        int x1, y1, x2 = -1, y2 = -1;
        void add(int x, int y) { x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y); }
    };
    Bounds boundsOf(std::vector<int> const& level, int width, int height, int own) {
        Bounds out{width, height};
        for (int y = 0; y < height; y++) {
            int const* row = &level[static_cast<size_t>(y) * width];
            int any = 0;
            for (int x = 0; x < width; x++) any |= row[x] == own;
            if (!any) continue;
            int from = 0, to = width - 1;
            while (row[from] != own) from++;
            while (row[to] != own) to--;
            out.add(from, y), out.add(to, y);
        }
        return out;
    }

    // Takes a stretch out of a row: `open` says which pixels are left, `sums` how many of them are before each one.
    void clearStretch(char* open, int* sums, int from, int size, int width) {
        int const less = sums[from + size] - sums[from], start = sums[from];
        if (!less) return;
        std::memset(open + from, 0, static_cast<size_t>(size));
        for (int x = from + 1; x <= from + size; x++) sums[x] = start;
        for (int x = from + size + 1; x <= width; x++) sums[x] -= less;
    }

    // Covers every pixel whose level is `own` with few rectangles. They may also run under higher levels.
    // This is called so often that it keeps its memory.
    std::vector<Box> coverOnce(std::vector<int> const& level, int width, Bounds const& bounds, int own, int strategy) {
        std::vector<Box> boxes;
        if (bounds.x2 < 0) return boxes;
        // Nothing outside these bounds can help.
        int const x1 = bounds.x1, y1 = bounds.y1, w = bounds.x2 - x1 + 1, h = bounds.y2 - y1 + 1;
        size_t const area = static_cast<size_t>(w) * h;
        struct Room {
            std::vector<char> usable, open, wanted;
            std::vector<int> left, right, up, down, prefix, times, seeds;
            std::vector<uint64_t> keys, more;
        };
        thread_local Room room;
        auto fit = [](auto& list, size_t size) {
            if (list.size() < size) list.resize(size);
            return list.data();
        };
        char* const usable = fit(room.usable, area);
        char* const open = fit(room.open, area);
        int* const left = fit(room.left, area);  // how far a row can be used from here
        int* const right = fit(room.right, area);
        int* const prefix = fit(room.prefix, static_cast<size_t>(w + 1) * h);  // open pixels left of x, per row
        auto& seeds = room.seeds;
        seeds.clear();
        for (int y = 0; y < h; y++) {
            int const* from = &level[static_cast<size_t>(y + y1) * width + x1];
            size_t const at = static_cast<size_t>(y) * w;
            char *can = usable + at, *must = open + at;
            for (int x = 0; x < w; x++) can[x] = from[x] >= own;
            for (int x = 0; x < w; x++) must[x] = from[x] == own;
            int *l = left + at, *r = right + at, *sums = prefix + static_cast<size_t>(y) * (w + 1);
            for (int x = 0, start = 0; x < w; x++) {
                start = can[x] ? start : x + 1;
                l[x] = start;
            }
            for (int x = w - 1, end = w - 1; x >= 0; x--) {
                end = can[x] ? end : x - 1;
                r[x] = end;
            }
            sums[0] = 0;
            for (int x = 0; x < w; x++) {
                sums[x + 1] = sums[x] + must[x];
                if (must[x]) seeds.push_back(static_cast<int>(at) + x);
            }
        }
        if (strategy <= 1) {
            // Pixels with the least room around them have the fewest options, so they choose first.
            int* const up = fit(room.up, area);
            int* const down = fit(room.down, area);
            for (int x = 0; x < w; x++) up[x] = usable[x];
            for (size_t i = w; i < area; i++) up[i] = usable[i] ? up[i - w] + 1 : 0;
            for (size_t i = area - w; i < area; i++) down[i] = usable[i];
            for (size_t i = area - w; i-- > 0;) down[i] = usable[i] ? down[i + w] + 1 : 0;
            auto& keys = room.keys;
            keys.clear();
            uint64_t most = 0;
            for (int i : seeds) {
                int const tall = up[i] + down[i] - 1, wide = right[i] - left[i] + 1;
                keys.push_back(static_cast<uint64_t>(strategy ? std::min(tall, wide) : tall * wide));
                most = std::max(most, keys.back());
            }
            // With their number behind it, those with the same room stay in order.
            int const bits = std::bit_width(area);
            for (size_t n = 0; n < seeds.size(); n++) keys[n] = keys[n] << bits | static_cast<uint64_t>(seeds[n]);
            sortNumbers(keys, room.more, most << bits | ((uint64_t(1) << bits) - 1), bits);
            for (size_t n = 0; n < seeds.size(); n++) seeds[n] = static_cast<int>(keys[n] & ((uint64_t(1) << bits) - 1));
        }
        else if (strategy == 2) std::reverse(seeds.begin(), seeds.end());
        else if (strategy == 3) {
            seeds.clear();
            for (int x = 0; x < w; x++) {
                for (int i = x; i < w * h; i += w) {
                    if (open[i]) seeds.push_back(i);
                }
            }
        }

        char* const wanted = fit(room.wanted, area);
        std::memcpy(wanted, open, area);
        for (int seed : seeds) {
            if (!open[seed]) continue;
            // Try every largest rectangle around this pixel and take the one that covers the most open pixels.
            int x = seed % w, y = seed / w, most = 0, topLeft = 0, topRight = w - 1;
            Box best{x, y, 1, 1};
            for (int top = y; top >= 0 && usable[top * w + x]; top--) {
                topLeft = std::max(topLeft, left[top * w + x]);
                topRight = std::min(topRight, right[top * w + x]);
                if (top > 0 && usable[(top - 1) * w + x] && left[(top - 1) * w + x] <= topLeft && right[(top - 1) * w + x] >= topRight) continue;
                int l = topLeft, r = topRight, bottom = y, gain = 0, counted = top - 1;
                while (true) {
                    while (bottom + 1 < h && usable[(bottom + 1) * w + x] && left[(bottom + 1) * w + x] <= l && right[(bottom + 1) * w + x] >= r) bottom++;
                    for (int row = counted + 1; row <= bottom; row++) gain += prefix[static_cast<size_t>(row) * (w + 1) + r + 1] - prefix[static_cast<size_t>(row) * (w + 1) + l];
                    counted = bottom;
                    if (gain > most) most = gain, best = {l, top, r - l + 1, bottom - top + 1};
                    if (bottom + 1 >= h || !usable[(bottom + 1) * w + x]) break;
                    bottom++;
                    l = std::max(l, left[bottom * w + x]);
                    r = std::min(r, right[bottom * w + x]);
                    gain = 0, counted = top - 1;  // narrower now, so count again
                }
            }
            for (int row = best.y; row < best.y + best.h; row++) clearStretch(open + static_cast<size_t>(row) * w, prefix + static_cast<size_t>(row) * (w + 1), best.x, best.w, w);
            boxes.push_back(best);
        }

        // Later rectangles can make earlier ones unnecessary.
        int* const times = fit(room.times, area);
        std::memset(times, 0, area * sizeof(int));
        auto add = [&](Box const& b, int by) {
            for (int y = b.y; y < b.y + b.h; y++) {
                int* row = times + static_cast<size_t>(y) * w;
                for (int x = b.x; x < b.x + b.w; x++) row[x] += by;
            }
        };
        for (auto const& b : boxes) add(b, 1);
        std::stable_sort(boxes.begin(), boxes.end(), [](Box const& a, Box const& b) { return a.w * a.h < b.w * b.h; });
        std::erase_if(boxes, [&](Box const& b) {
            for (int y = b.y; y < b.y + b.h; y++) {
                for (int i = y * w + b.x; i < y * w + b.x + b.w; i++) {
                    if (wanted[i] && times[i] < 2) return false;
                }
            }
            add(b, -1);
            return true;
        });
        for (auto& b : boxes) b.x += x1, b.y += y1;
        return boxes;
    }
    std::vector<Box> coverOnce(std::vector<int> const& level, int width, int height, int own, int strategy) {
        return coverOnce(level, width, boundsOf(level, width, height, own), own, strategy);
    }

    std::vector<Box> cover(std::vector<int> const& level, int w, int h, int own, bool thorough) {
        auto const bounds = boundsOf(level, w, h, own);
        auto best = coverOnce(level, w, bounds, own, 0);
        for (int strategy = 1; thorough && strategy < 5; strategy++) {
            if (auto next = coverOnce(level, w, bounds, own, strategy); next.size() < best.size()) best = std::move(next);
        }
        return best;
    }

    // Like cover(), but also with squares that are turned by 45 degrees. On slopes, one of them replaces a whole staircase.
    std::vector<Box> coverSlopes(std::vector<int> const& level, int width, int height, int own, bool thorough) {
        auto best = cover(level, width, height, own, thorough);
        if (best.size() < 3) return best;
        // Noise has no slopes, and looking for them would take long.
        if (best.size() > 150 && std::count(level.begin(), level.end(), own) < static_cast<int>(best.size()) * 3) return best;
        int x1 = width, y1 = height, x2 = -1, y2 = -1;
        for (int i = 0; i < width * height; i++) {
            if (level[i] == own) x1 = std::min(x1, i % width), x2 = std::max(x2, i % width), y1 = std::min(y1, i / width), y2 = std::max(y2, i / width);
        }
        int w = x2 - x1 + 1, h = y2 - y1 + 1, side = w + h - 1;
        // Turned picture: columns are x + y, rows are x - y. Every second place lies between pixels and may be covered freely.
        auto findTurned = [&](std::vector<int> const& now, int strategy) {
            std::vector<int> turned(static_cast<size_t>(side) * side, own - 1);
            for (int v = 0; v < side; v++) {
                for (int u = (v + h) % 2; u < side; u += 2) turned[v * side + u] = own + 1;
            }
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) turned[(x - y + h - 1) * side + x + y] = now[(y + y1) * width + x + x1];
            }
            auto boxes = coverOnce(turned, side, side, own, strategy);
            for (auto& b : boxes) {
                b.turned = true, b.y -= h - 1;
                // A single row can begin or end between pixels.
                if (b.h == 1 && (b.x + b.y) & 1) b.x++, b.w--;
                if (b.h == 1 && !(b.w & 1)) b.w--;
                if (b.w == 1 && (b.x + b.y) & 1) b.y++, b.h--;
                if (b.w == 1 && !(b.h & 1)) b.h--;
                b.x += x1 + y1, b.y += x1 - y1;
            }
            return boxes;
        };
        // Takes the boxes that bring at least `least` pixels, the best ones first, and marks what they cover as done.
        auto take = [&](std::vector<int>& now, std::vector<Box> const& boxes, int least, std::vector<Box>& out) {
            auto gainOf = [&](Box const& b) {
                int gain = 0;
                eachPixel(b, [&](int x, int y) { gain += now[y * width + x] == own; });
                return gain;
            };
            std::priority_queue<std::pair<int, int>> queue;
            for (int n = 0; n < static_cast<int>(boxes.size()); n++) queue.push({gainOf(boxes[n]), -n});
            while (!queue.empty() && queue.top().first >= least) {
                auto [before, minus] = queue.top();
                queue.pop();
                auto const& b = boxes[-minus];
                int gain = gainOf(b);
                if (gain < before) {
                    if (gain >= least) queue.push({gain, minus});
                    continue;
                }
                eachPixel(b, [&](int x, int y) {
                    if (now[y * width + x] == own) now[y * width + x] = own + 1;
                });
                out.push_back(b);
            }
        };
        std::vector<int> times(level.size());
        auto prune = [&](std::vector<Box>& boxes) {
            std::fill(times.begin(), times.end(), 0);
            for (auto const& b : boxes) eachPixel(b, [&](int x, int y) { times[y * width + x]++; });
            std::stable_sort(boxes.begin(), boxes.end(), [](Box const& a, Box const& b) { return a.w * a.h * (a.turned ? 1 : 2) < b.w * b.h * (b.turned ? 1 : 2); });
            std::erase_if(boxes, [&](Box const& b) {
                bool needed = false;
                eachPixel(b, [&](int x, int y) { needed |= level[y * width + x] == own && times[y * width + x] < 2; });
                if (!needed) eachPixel(b, [&](int x, int y) { times[y * width + x]--; });
                return !needed;
            });
        };
        auto const straight = best;
        std::vector<int> const limits = thorough ? std::vector<int>{7, 14, 28, 60} : std::vector<int>{12};  // smaller ones would only be ragged corners
        for (int strategy = 0; strategy < (thorough ? 2 : 1); strategy++) {
            auto const turned = findTurned(level, strategy);
            for (int limit : limits) {
                // Slopes first, then straight ones for the rest. And the other way around.
                std::vector<Box> some;
                auto now = level;
                take(now, turned, limit, some);
                if (!some.empty()) {
                    for (auto const& b : cover(now, width, height, own, false)) some.push_back(b);
                    prune(some);
                    if (some.size() < best.size()) best = some;
                }
                if (!thorough || limit == 14 || limit == 28) continue;
                some.clear(), now = level;
                take(now, straight, limit * 4, some);
                auto rest = findTurned(now, strategy);
                take(now, rest, 7, some);
                for (auto const& b : cover(now, width, height, own, false)) some.push_back(b);
                prune(some);
                if (some.size() < best.size()) best = std::move(some);
            }
        }
        return best;
    }

    using Mask = unsigned _BitInt(256);  // one bit per color
    static_assert(sizeof(Mask) * 8 >= kMostColors);
    constexpr int kFree = -2;    // a pixel where most frames show something else

    // From the bottom up. Uses that a swap of two neighbors only changes those two layers.
    std::vector<int> findOrder(std::vector<int> const& pixels, int w, int h, int colors, bool thorough, bool slopes = false, Meter meter = {}) {
        std::vector<int> amount(colors), order;
        std::vector<Bounds> bounds(colors, {w, h});
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (int p = pixels[static_cast<size_t>(y) * w + x]; p >= 0) amount[p]++, bounds[p].add(x, y);
            }
        }
        for (int c = 0; c < colors; c++) {
            if (amount[c]) order.push_back(c);
        }
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return amount[a] > amount[b]; });

        // The limit counts work instead of time, so results do not depend on how fast the PC is.
        size_t budget = slopes ? std::clamp<size_t>(2'000'000 / pixels.size(), 30, 300) : thorough ? std::clamp<size_t>(12'000'000 / pixels.size(), 200, 3000) : std::clamp<size_t>(1'500'000 / pixels.size(), 30, 300);
        using Key = std::pair<int, Mask>;
        std::map<Key, int> known, ready;
        // How many objects a color takes if those in `later` lie above it.
        auto count = [&](Key const& key) {
            std::array<int, kMostColors> levels;
            for (int c = 0; c < colors; c++) levels[c] = key.second >> c & 1 ? 1 : -1;
            levels[key.first] = 0;
            // Only the part of the picture where the color is matters.
            auto const& b = bounds[key.first];
            int const across = b.x2 - b.x1 + 1, down = b.y2 - b.y1 + 1;
            thread_local std::vector<int> level;
            level.resize(static_cast<size_t>(across) * down);
            for (int y = 0; y < down; y++) {
                int const* from = &pixels[static_cast<size_t>(y + b.y1) * w + b.x1];
                int* to = &level[static_cast<size_t>(y) * across];
                for (int x = 0; x < across; x++) to[x] = from[x] < 0 ? -1 : levels[from[x]];
            }
            return static_cast<int>((slopes ? coverSlopes(level, across, down, 0, false) : coverOnce(level, across, {0, 0, across - 1, down - 1}, 0, 0)).size());
        };
        auto cost = [&](int color, Mask later) {
            auto [it, fresh] = known.try_emplace({color, later});
            if (fresh) {
                meter.set(known.size() / static_cast<double>(budget));
                auto early = ready.find(it->first);
                it->second = early != ready.end() ? early->second : count(it->first);
            }
            return it->second;
        };
        // Calls action(key) for what total() is going to ask for.
        auto eachKey = [&](std::vector<int> const& some, size_t from, size_t to, auto&& action) {
            Mask later = 0;
            for (size_t i = from; i < some.size(); i++) later |= Mask{1} << some[i];
            for (size_t i = from; i <= to; i++) {
                later &= ~(Mask{1} << some[i]);
                action(Key{some[i], later});
            }
        };
        auto total = [&](std::vector<int> const& some, size_t from, size_t to) {
            int sum = 0;
            eachKey(some, from, to, [&](Key const& key) { sum += cost(key.first, key.second); });
            return sum;
        };
        // Most changes are no better. So while one is looked at, other threads already count for the next ones, as if none of them were.
        // What they find is only used once it is asked for, so the outcome is the same as without them.
        int const helpers = thorough && Crew::current() ? Crew::current()->size() : 1;
        std::vector<Key> ahead;
        auto want = [&](std::vector<int> const& some, size_t from, size_t to) {
            eachKey(some, from, to, [&](Key const& key) {
                if (!known.contains(key) && !ready.contains(key) && std::find(ahead.begin(), ahead.end(), key) == ahead.end()) ahead.push_back(key);
            });
        };
        auto prepare = [&] {
            std::vector<int> found(ahead.size());
            Crew::current()->run(static_cast<int>(ahead.size()), [&](int n) { found[n] = count(ahead[n]); });
            for (size_t n = 0; n < ahead.size(); n++) ready[ahead[n]] = found[n];
            ahead.clear();
        };
        size_t const enough = static_cast<size_t>(helpers) * 2;
        // Whether the next one needs anything that is not there yet.
        auto missing = [&](std::vector<int> const& some, size_t from, size_t to) {
            bool any = false;
            eachKey(some, from, to, [&](Key const& key) { any |= !known.contains(key) && !ready.contains(key); });
            return any;
        };
        auto swapped = [&](size_t i) {
            auto next = order;
            std::swap(next[i], next[i + 1]);
            return next;
        };
        auto moved = [&](size_t i, size_t j) {
            auto next = order;
            next.erase(next.begin() + i);
            next.insert(next.begin() + j, order[i]);
            return next;
        };
        for (bool better = true; better && known.size() < budget;) {
            better = false;
            for (size_t i = 0; i + 1 < order.size() && known.size() < budget; i++) {
                auto next = swapped(i);
                if (helpers > 1 && (missing(next, i, i + 1) || missing(order, i, i + 1))) {
                    for (size_t k = i; k + 1 < order.size() && ahead.size() < enough; k++) want(swapped(k), k, k + 1), want(order, k, k + 1);
                    prepare();
                }
                if (total(next, i, i + 1) < total(order, i, i + 1)) order = std::move(next), better = true;
            }
        }
        for (bool better = thorough; better && known.size() < budget;) {
            better = false;
            for (size_t i = 0; i < order.size(); i++) {
                for (size_t j = 0; j < order.size() && known.size() < budget; j++) {
                    if (i == j) continue;
                    auto next = moved(i, j);
                    if (helpers > 1 && (missing(next, std::min(i, j), std::max(i, j)) || missing(order, std::min(i, j), std::max(i, j)))) {
                        for (size_t a = i, b = j; a < order.size() && ahead.size() < enough; ++b < order.size() || (a++, b = 0)) {
                            if (a != b) want(moved(a, b), std::min(a, b), std::max(a, b)), want(order, std::min(a, b), std::max(a, b));
                        }
                        prepare();
                    }
                    if (total(next, std::min(i, j), std::max(i, j)) < total(order, std::min(i, j), std::max(i, j))) order = std::move(next), better = true;
                }
            }
        }
        return order;
    }

    // Every color gets a second place further up. Moves each small patch to where it saves the most.
    std::vector<int> movePatches(std::vector<int> const& pixels, std::vector<int> level, int w, int h, int colors) {
        std::vector<char> seen(pixels.size());
        std::vector<std::vector<int>> patches;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || pixels[start] < 0) continue;
            std::vector<int> patch{start};
            seen[start] = 1;
            for (size_t n = 0; n < patch.size(); n++) {
                int i = patch[n], x = i % w, y = i / w;
                auto visit = [&](int next) {
                    if (seen[next] || pixels[next] != pixels[start]) return;
                    seen[next] = 1;
                    patch.push_back(next);
                };
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            }
            patches.push_back(std::move(patch));
        }
        // Whether a patch is better off in its other place. Looks at the levels as they are now and changes nothing.
        auto better = [&](std::vector<int> const& patch, Bounds const& b) {
            thread_local std::vector<int> window;
            int const ww = b.x2 - b.x1 + 1, wh = b.y2 - b.y1 + 1;
            int const now = level[patch[0]], other = now < colors ? now + colors : now - colors, low = std::min(now, other), high = std::max(now, other);
            window.resize(static_cast<size_t>(ww) * wh);
            for (int y = 0; y < wh; y++) std::copy_n(level.begin() + static_cast<ptrdiff_t>(y + b.y1) * w + b.x1, ww, window.begin() + static_cast<ptrdiff_t>(y) * ww);
            auto count = [&] {
                std::array<Bounds, kMostColors + 1> where;
                std::fill_n(where.begin(), high - low + 1, Bounds{ww, wh});
                for (int y = 0; y < wh; y++) {
                    for (int x = 0; x < ww; x++) {
                        if (int l = window[y * ww + x]; l >= low && l <= high) where[l - low].add(x, y);
                    }
                }
                size_t sum = 0;
                for (int l = low; l <= high; l++) {
                    if (where[l - low].x2 >= 0) sum += coverOnce(window, ww, where[l - low], l, 0).size();
                }
                return sum;
            };
            size_t const before = count();
            for (int i : patch) window[(i / w - b.y1) * ww + i % w - b.x1] = other;
            return count() < before;
        };
        std::vector<Bounds> windows;
        std::vector<int> compact;  // those that are worth a look
        for (auto const& patch : patches) {
            Bounds b{w, h, 0, 0};
            for (int i : patch) b.add(i % w, i / w);
            b = {std::max(0, b.x1 - 3), std::max(0, b.y1 - 3), std::min(w - 1, b.x2 + 3), std::min(h - 1, b.y2 + 3)};
            if ((b.x2 - b.x1 + 1) * (b.y2 - b.y1 + 1) <= 1600) compact.push_back(static_cast<int>(windows.size()));
            windows.push_back(b);
        }
        // Several at a time, each as if the others stayed. If one of them does move, those after it that can see it look again.
        constexpr int kTogether = 64;
        std::array<char, kTogether> yes;
        for (int pass = 0; pass < 2; pass++) {
            bool moved = false;
            for (size_t from = 0; from < compact.size(); from += kTogether) {
                int const count = static_cast<int>(std::min<size_t>(kTogether, compact.size() - from));
                parallel((count + 7) / 8, [&](int part) {
                    for (int n = part * 8; n < std::min(count, part * 8 + 8); n++) yes[n] = better(patches[compact[from + n]], windows[compact[from + n]]);
                });
                std::vector<Bounds const*> changed;
                for (int n = 0; n < count; n++) {
                    auto const& patch = patches[compact[from + n]];
                    auto const& b = windows[compact[from + n]];
                    if (std::any_of(changed.begin(), changed.end(), [&](Bounds const* c) { return c->x1 <= b.x2 && c->x2 >= b.x1 && c->y1 <= b.y2 && c->y2 >= b.y1; })) yes[n] = better(patch, b);
                    if (!yes[n]) continue;
                    int const now = level[patch[0]], other = now < colors ? now + colors : now - colors;
                    for (int i : patch) level[i] = other;
                    changed.push_back(&b), moved = true;
                }
            }
            if (!moved) break;
        }
        return level;
    }

    // Turns a picture into rectangles, one color after the other from the bottom up.
    std::vector<Rect> layered(std::vector<int> const& pixels, int w, int h, int colors, bool thorough, bool slopes, bool slopedOrder = false, Meter meter = {}) {
        auto order = findOrder(pixels, w, h, colors, thorough, slopedOrder, meter.part(0, .6));
        int count = static_cast<int>(order.size());
        std::vector<int> rank(colors), level(pixels.size(), -1);
        for (int i = 0; i < count; i++) rank[order[i]] = i;
        for (size_t i = 0; i < pixels.size(); i++) {
            if (pixels[i] >= 0) level[i] = rank[pixels[i]];
        }
        auto build = [&](std::vector<int> const& levels, Meter part) {
            std::vector<std::vector<Box>> parts(count * 2ull);
            auto one = [&](int l) { parts[l] = slopes ? coverSlopes(levels, w, h, l, thorough) : cover(levels, w, h, l, thorough); };
            if (thorough || pixels.size() > 60000) parallel(count * 2, one, part);
            else for (int l = 0; l < count * 2; l++) one(l);
            std::vector<Rect> out;
            for (int l = 0; l < count * 2; l++) {
                for (auto const& b : parts[l]) out.push_back({b.x, b.y, b.w, b.h, order[l % count], l, 0, b.turned});
            }
            return out;
        };
        auto out = build(level, meter.part(.6, .75));
        if (!thorough) return out;
        if (auto next = build(movePatches(pixels, level, w, h, count), meter.part(.8, 1)); next.size() < out.size()) out = std::move(next);

        // Only what really overlaps needs an order, which keeps the game's Z order numbers small.
        std::vector<int> top(pixels.size());
        // Turned ones also touch the pixels next to them.
        auto touched = [&](Rect r, auto&& action) {
            if (r.turned) r.x--, r.y--, r.w += 2, r.h += 2;
            eachPixel(r, [&](int x, int y) {
                if (x >= 0 && y >= 0 && x < w && y < h) action(top[y * w + x]);
            });
        };
        for (size_t from = 0; from < out.size();) {
            size_t to = from;
            int layer = out[from].layer;
            while (to < out.size() && out[to].layer == layer) to++;
            for (size_t i = from; i < to; i++) {
                int most = 0;
                touched(out[i], [&](int& t) { most = std::max(most, t); });
                out[i].layer = most;
            }
            for (size_t i = from; i < to; i++) {
                touched(out[i], [&](int& t) { t = std::max(t, out[i].layer + 1); });
            }
            from = to;
        }
        std::stable_sort(out.begin(), out.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
        return out;
    }

    float apart(Lab const& a, Lab const& b) {
        return std::sqrt(distance(a, b));
    }

    // The same for all pairs of a few colors.
    struct Apart {
        size_t count;
        std::vector<float> all;
        explicit Apart(std::vector<Lab> const& tones) : count(tones.size()), all(count * count) {
            for (size_t a = 0; a < count; a++) {
                for (size_t b = 0; b < count; b++) all[a * count + b] = apart(tones[a], tones[b]);
            }
        }
        float operator()(int a, int b) const { return all[a * count + b]; }
    };

    // Edges in images are blurred. Pixels that are only a mix of the colors on both sides become one of the two.
    // Goes by the original color: with few colors, the nearest one to such a mix can be one that is not there at all.
    void sharpen(std::vector<int>& pixels, int w, int h, std::vector<Lab> const& tones, std::vector<Lab> const& original) {
        for (int round = 0; round < 2; round++) {
            auto const before = pixels;
            for (int i = 0; i < w * h; i++) {
                int x = i % w, y = i / w, own = before[i], best = own;
                if (own < 0) continue;
                float least = .12f;  // how much of a detour it is from one side over this color to the other
                for (auto [dx, dy] : {std::pair{1, 0}, {0, 1}, {1, 1}, {1, -1}}) {
                    for (auto [back, on] : {std::pair{1, 1}, {1, 2}, {2, 1}}) {
                        int xa = x - dx * back, ya = y - dy * back, xb = x + dx * on, yb = y + dy * on;
                        if (std::min({xa, ya, xb, yb}) < 0 || std::max(xa, xb) >= w || std::max(ya, yb) >= h) continue;
                        int a = before[ya * w + xa], b = before[yb * w + xb];
                        if (a < 0 || b < 0 || a == own || b == own) continue;
                        float whole = apart(tones[a], tones[b]), first = apart(tones[a], original[i]), second = apart(original[i], tones[b]);
                        if (whole < .3f) continue;
                        if (float detour = (first + second) / whole - 1; detour < least) least = detour, best = first < second ? a : b;
                    }
                }
                pixels[i] = best;
            }
        }
    }

    // Stems, wires and the like: thin, long and clearly different from what is around them. Each bit of one hardly shows,
    // but a line with holes looks broken, so what makes pictures simpler has to leave all of it alone.
    std::vector<char> linesIn(std::vector<int> const& pixels, int w, int h, std::vector<Lab> const& tones) {
        constexpr int kLongEnough = 9, kBetween = 5;  // the shorter one between leaves, for example
        constexpr float kClear = .1f;
        std::vector<char> thick(pixels.size()), seen(pixels.size()), out(pixels.size());
        for (int y = 0; y + 2 < h; y++) {
            for (int x = 0; x + 2 < w; x++) {
                int own = pixels[y * w + x];
                bool same = true;
                for (int n = 1; n < 9 && same; n++) same = pixels[(y + n / 3) * w + x + n % 3] == own;
                for (int n = 0; n < 9 && same; n++) thick[(y + n / 3) * w + x + n % 3] = 1;
            }
        }
        std::vector<int> line;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || thick[start] || pixels[start] < 0) continue;
            int const own = pixels[start];
            int x1 = w, x2 = 0, y1 = h, y2 = 0, borders = 0;
            float contrast = 0;
            bool goesOn = false;  // as something thicker
            line.assign(1, start);
            seen[start] = 1;
            for (size_t n = 0; n < line.size(); n++) {
                int x = line[n] % w, y = line[n] / w;
                x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                for (int side = 0; side < 9; side++) {
                    int nx = x + side % 3 - 1, ny = y + side / 3 - 1;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    int next = ny * w + nx;
                    if (pixels[next] == own) {
                        goesOn |= thick[next] != 0;
                        if (!seen[next] && !thick[next]) seen[next] = 1, line.push_back(next);
                    }
                    else if (side % 2 && pixels[next] >= 0) contrast += apart(tones[own], tones[pixels[next]]), borders++;
                }
            }
            if (std::max(x2 - x1, y2 - y1) + 1 < (goesOn ? kBetween : kLongEnough) || contrast < kClear * borders) continue;
            for (int i : line) out[i] = 1;
        }
        return out;
    }

    std::vector<std::vector<char>> linesIn(std::vector<std::vector<int>> const& pictures, int w, int h, std::vector<Lab> const& tones) {
        std::vector<std::vector<char>> out(pictures.size());
        parallel(static_cast<int>(pictures.size()), [&](int f) { out[f] = linesIn(pictures[f], w, h, tones); });
        return out;
    }

    // Takes out rectangles that hardly change the picture. `least` is the visible difference one has to make:
    // the color distance to what would show instead, summed over its pixels. Never opens holes.
    bool dropWeak(Result& result, std::vector<int> const& target, std::vector<Lab> const& tones, float least, std::vector<char> const& lines = {}) {
        constexpr float kHole = 1000.f;
        int w = result.width;
        std::vector<Stack> stacks(result.pixels.size());
        Apart const between(tones);
        for (int n = 0; n < static_cast<int>(result.rects.size()); n++) {
            auto const& r = result.rects[n];
            eachPixel(r, [&](int x, int y) { stacks[y * w + x].push_back(n); });
        }
        std::vector<char> gone(result.rects.size());
        bool any = false;
        for (float limit : {least / 4, least / 2, least}) {  // the least visible ones first
            for (int n = 0; n < static_cast<int>(result.rects.size()); n++) {
                if (gone[n]) continue;
                auto const& r = result.rects[n];
                float loss = 0;
                eachPixel(r, [&](int x, int y) {
                    auto const& stack = stacks[y * w + x];
                    if (loss >= limit + 50 || stack.back() != n) return;
                    if (stack.size() < 2) {
                        loss += kHole;
                        return;
                    }
                    if (int i = y * w + x; !lines.empty() && lines[i] && r.color == target[i] && result.rects[stack[stack.size() - 2]].color != r.color) loss += kHole;
                    int const want = target[y * w + x];
                    loss += between(result.rects[stack[stack.size() - 2]].color, want) - between(r.color, want);
                });
                if (loss >= limit) continue;
                gone[n] = 1;
                any = true;
                eachPixel(r, [&](int x, int y) { stacks[y * w + x].remove(n); });
            }
        }
        std::vector<Rect> kept;
        for (size_t n = 0; n < gone.size(); n++) {
            if (!gone[n]) kept.push_back(result.rects[n]);
        }
        result.rects = std::move(kept);
        return any;
    }

    // Lets pixels take a neighbor's color where that hardly shows. Every border between two colors costs `border`,
    // so ragged edges between similar shades become clean, while lines and spots with real contrast stay.
    // The frame before and after count as neighbors too, with `flicker` as the cost of a change.
    void smooth(std::vector<std::vector<int>>& frames, int w, int h, std::vector<Lab> const& tones, std::vector<std::vector<Lab>> const& originals, float border, float flicker, std::vector<std::vector<char>> const& lines = {}) {
        auto const targets = frames;
        Apart const between(tones);
        int amount = static_cast<int>(frames.size());
        for (int round = 0; round < 8; round++) {
            bool changed = false;
            for (int f = 0; f < amount; f++) {
                auto& pixels = frames[f];
                auto const &before = frames[(f + amount - 1) % amount], &after = frames[(f + 1) % amount];
                for (int half = 0; half < 2; half++) {  // like a chessboard, so no direction is favored
                    for (int y = 0; y < h; y++) {
                        for (int x = (y + half) % 2; x < w; x += 2) {
                            int i = y * w + x, around[6], count = 0;
                            if (pixels[i] < 0 || (!lines.empty() && lines[f][i])) continue;
                            if (x) around[count++] = pixels[i - 1];
                            if (x + 1 < w) around[count++] = pixels[i + 1];
                            if (y) around[count++] = pixels[i - w];
                            if (y + 1 < h) around[count++] = pixels[i + w];
                            int beside = count;
                            if (amount > 1) around[count++] = before[i], around[count++] = after[i];
                            if (std::all_of(around, around + count, [&](int c) { return c == pixels[i]; })) continue;
                            auto cost = [&](int color) {
                                float sum = (apart(tones[color], originals[f][i]) + between(color, targets[f][i])) / 2;
                                for (int n = 0; n < count; n++) sum += around[n] != color ? n < beside ? border : flicker : 0;
                                return sum;
                            };
                            int best = pixels[i];
                            float least = cost(best) - 1e-5f;
                            for (int n = 0; n < count; n++) {
                                if (around[n] < 0 || around[n] == best) continue;
                                if (float c = cost(around[n]); c < least) least = c, best = around[n];
                            }
                            if (best != pixels[i]) pixels[i] = best, changed = true;
                        }
                    }
                }
            }
            if (!changed) break;
        }
    }

    // All frames in one size, before they get their palette.
    struct Sized {
        int width = 0, height = 0, fineness = 1;
        bool exact = false;
        std::vector<Image> fine, coarse;
        std::vector<std::vector<Lab>> originals;
    };
    Sized sizedTo(std::span<Image const> images, int detail) {
        Sized out;
        int count = static_cast<int>(images.size()), width = images[0].width, height = images[0].height;
        double ratio = static_cast<double>(detail) / std::max(width, height);
        out.exact = ratio >= 1;
        out.width = out.exact ? width : std::max(1, static_cast<int>(std::lround(width * ratio)));
        out.height = out.exact ? height : std::max(1, static_cast<int>(std::lround(height * ratio)));
        // Choose colors at a higher resolution and let each pixel vote. Plain averaging would
        // invent muddy in-between colors along every edge, which look bad and cost objects.
        out.fineness = out.exact ? 1 : detail > 128 || count > 1 ? 2 : 4;
        out.fine.resize(count), out.coarse.resize(count), out.originals.resize(count);
        parallel(count, [&](int f) {
            out.coarse[f] = resample(images[f], out.width, out.height);
            if (!out.exact) out.fine[f] = resample(images[f], out.width * out.fineness, out.height * out.fineness);
            auto const& from = out.coarse[f].rgba;
            out.originals[f].reserve(from.size() / 4);
            for (size_t i = 0; i < from.size(); i += 4) out.originals[f].push_back(toLab({from[i], from[i + 1], from[i + 2]}));
        });
        return out;
    }

    // Gives all frames one palette. Fills everything of the result but the rectangles.
    bool quantize(Sized const& sized, Options const& options, Result& out) {
        int const count = static_cast<int>(sized.coarse.size()), fineness = sized.fineness;
        bool const exact = sized.exact;
        auto const &coarse = sized.coarse, &fine = exact ? sized.coarse : sized.fine;
        out.width = sized.width, out.height = sized.height;
        out.pictures.resize(count);
        // One palette for all frames, or colors would change from frame to frame.
        Image all;
        // Pixel art has few colors, and one that shows up only for a moment is as real as the others.
        if (options.pixelArt && exact && count > 1) all = everyColor(coarse, options.colors);
        auto palette = makePalette(!all.rgba.empty() ? all : count > 1 ? sampled(fine, 2) : fine[0], options.colors);
        if (palette.empty()) {
            out.error = "Nothing is left of the image. It is fully transparent.";
            return false;
        }
        parallel(count, [&](int f) {
            auto& pixels = out.pictures[f] = assign(coarse[f], palette);
            if (exact) return;  // every pixel would only vote for itself
            auto votes = assign(fine[f], palette);
            for (int y = 0; y < out.height; y++) {
                for (int x = 0; x < out.width; x++) {
                    int& pixel = pixels[y * out.width + x];
                    if (pixel < 0) continue;
                    std::array<int, kMostColors> amount{};
                    int best = -1, solid = 0;
                    for (int n = 0; n < fineness * fineness; n++) {
                        int v = votes[(y * fineness + n / fineness) * fine[f].width + x * fineness + n % fineness];
                        if (v < 0) continue;
                        solid++;
                        amount[v]++;
                        if (best < 0 || amount[v] > amount[best]) best = v;
                    }
                    if (best < 0) continue;
                    if (amount[best] * 2 < solid) {
                        // No clear winner: the one closest to the average, but never a color that is not there.
                        for (int v = 0; v < kMostColors; v++) {
                            if (amount[v] && distance(palette[v], palette[pixel]) < distance(palette[best], palette[pixel])) best = v;
                        }
                    }
                    pixel = best;
                }
            }
        });

        // Colors that become the same once rounded for the game count as one.
        std::vector<char> used(palette.size());
        for (auto const& picture : out.pictures) {
            for (int p : picture) {
                if (p >= 0) used[p] = 1;
            }
        }
        std::vector<int> merged(palette.size());
        for (size_t n = 0; n < palette.size(); n++) {
            if (!used[n]) continue;
            auto tone = toHsv(fromLab(palette[n]));
            auto shown = fromHsv(tone);
            auto same = std::find_if(out.palette.begin(), out.palette.end(), [&](Color const& c) { return c == shown; });  // std::find does not compile for this type with MSVC 14.52
            merged[n] = static_cast<int>(same - out.palette.begin());
            if (same != out.palette.end()) continue;
            out.palette.push_back(shown);
            out.tones.push_back(tone);
        }
        for (auto& picture : out.pictures) {
            for (int& p : picture) {
                if (p >= 0) p = merged[p];
            }
        }
        for (int p : out.pictures[0]) out.opaque += p >= 0;
        if (out.palette.empty()) {
            out.error = "Nothing is left of the image. It is almost fully transparent.";
            return false;
        }
        return true;
    }

    // Many tries only differ in how much they leave out. What they have in common is only made once.
    class Prepared {
    public:
        struct Colored {
            std::once_flag once;
            Result result;
            bool good = false;
        };
        explicit Prepared(std::span<Image const> images) : m_images(images) {}
        std::vector<std::vector<Lab>> const& originals(int detail) { return sized(detail).originals; }
        // Like quantize().
        bool make(int detail, Options const& options, Result& out) {
            Colored* colored;
            {
                std::lock_guard hold(m_lock);
                auto& place = m_colored[{detail, options.colors}];
                if (!place) place = std::make_unique<Colored>();
                colored = place.get();
            }
            std::call_once(colored->once, [&] { colored->good = quantize(sized(detail), options, colored->result); });
            out = colored->result;
            return colored->good;
        }

    private:
        struct Entry {
            std::once_flag once;
            Sized sized;
        };
        Sized const& sized(int detail) {
            Entry* entry;
            {
                std::lock_guard hold(m_lock);
                auto& place = m_sized[detail];
                if (!place) place = std::make_unique<Entry>();
                entry = place.get();
            }
            std::call_once(entry->once, [&] { entry->sized = sizedTo(m_images, detail); });
            return entry->sized;
        }
        std::span<Image const> m_images;
        std::mutex m_lock;
        std::map<int, std::unique_ptr<Entry>> m_sized;
        std::map<std::pair<int, int>, std::unique_ptr<Colored>> m_colored;
    };

    void finish(Result& out, Options const& options) {
        std::vector<char> seen(out.palette.size());
        for (auto const& picture : out.pictures) {
            for (int p : picture) {
                if (p >= 0) seen[p] = 1;
            }
        }
        out.shades = static_cast<int>(std::count(seen.begin(), seen.end(), char(1)));
        out.detail = std::max(out.width, out.height);
        out.colors = options.colors;
        out.simplify = options.simplify;
    }

    // Turned squares either cut or overlap the corners of the pixels along their edges. Takes what fits better for each:
    // no gaps, no colors from below that do not belong there, and nothing thin next to it gets lost.
    void fitSlopes(Result& out) {
        constexpr int kFine = 4;
        int w = out.width, h = out.height, fw = w * kFine, fh = h * kFine;
        auto pixelAt = [&](int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? -1 : out.pixels[y * w + x]; };
        std::vector<Lab> tones;
        for (auto const& c : out.palette) tones.push_back(toLab(c));
        // How much a wrong color at a fine place would stand out.
        auto wrong = [&](int x, int y, int color) {
            int px = x / kFine, py = y / kFine, dx = x % kFine, dy = y % kFine;
            int own = pixelAt(px, py);
            if (color == own) return 0.f;
            float loss = color < 0 || own < 0 ? 5.f : apart(tones[color], tones[own]);
            if ((dx == 1 || dx == 2) && (dy == 1 || dy == 2)) return loss;
            // A corner may only be cut by the color on both sides of it. That is what a slope looks like.
            return color != pixelAt(px + (dx < 2 ? -1 : 1), py) || color != pixelAt(px, py + (dy < 2 ? -1 : 1)) ? loss : 0.f;
        };
        // Calls action(index, x, y) for all fine places under a rectangle, or only those along one side that can be cut.
        auto each = [&](Rect const& r, int side, auto&& action) {
            if (!r.turned) {
                for (int y = r.y * kFine; y < (r.y + r.h) * kFine; y++) {
                    for (int x = r.x * kFine; x < (r.x + r.w) * kFine; x++) action(y * fw + x, x, y);
                }
                return;
            }
            int u1 = r.x, u2 = r.x + r.w - 1, v1 = r.y, v2 = r.y + r.h - 1;
            int left = std::max(0, (u1 + v1) / 2 - 2), right = std::min(w - 1, (u2 + v2) / 2 + 2), top = std::max(0, (u1 - v2) / 2 - 2), bottom = std::min(h - 1, (u2 - v1) / 2 + 2);
            for (int y = top * kFine; y < (bottom + 1) * kFine; y++) {
                for (int x = left * kFine; x < (right + 1) * kFine; x++) {
                    float px = (x + .5f) / kFine - .5f, py = (y + .5f) / kFine - .5f, u = px + py, v = px - py;
                    float past[] = {u1 - u, u - u2, v1 - v, v - v2};
                    bool in = side < 0 || past[side] > .5f;
                    for (int s = 0; s < 4; s++) in &= past[s] <= r.grow[s];
                    if (in) action(y * fw + x, x, y);
                }
            }
        };
        if (std::none_of(out.rects.begin(), out.rects.end(), [](Rect const& r) { return r.turned; })) return;
        std::vector<Stack> stacks(static_cast<size_t>(fw) * fh);
        for (int n = 0; n < static_cast<int>(out.rects.size()); n++) each(out.rects[n], -1, [&](int i, int, int) { stacks[i].push_back(n); });
        for (int n = static_cast<int>(out.rects.size()) - 1; n >= 0; n--) {
            auto& r = out.rects[n];
            if (!r.turned) continue;
            for (int side = 0; side < 4; side++) {
                float grown = 0, cut = 0;
                each(r, side, [&](int i, int x, int y) {
                    auto const& stack = stacks[i];
                    if (stack.back() != n) return;
                    grown += wrong(x, y, r.color);
                    cut += wrong(x, y, stack.size() > 1 ? out.rects[stack[stack.size() - 2]].color : -1);
                });
                if (cut > grown) continue;
                each(r, side, [&](int i, int, int) { stacks[i].remove(n); });
                r.grow[side] = .5f;
            }
        }
    }

    void polishStill(Result& out, double budget, Meter meter);
    void refine(Result& out, std::vector<Lab> const& original, Meter meter);
    // How many pixels the last pass may look at. Far more than this finds hardly anything new.
    double polishFor(size_t pixels) { return std::min(150e6, pixels * 15000.); }

    // Lets others see how far it is. Quick tries only if they are finer than what was there before.
    constexpr int kPaint = 100000;
    void showLive(Options const& options, Result const& r, std::vector<int> const& pixels, int rank) {
        if (!options.live || r.palette.empty()) return;
        {
            std::lock_guard hold(options.live->lock);
            if (rank <= options.live->rank) return;
            options.live->rank = rank;
        }
        std::vector<uint8_t> data(pixels.size() * 4);
        for (size_t i = 0; i < pixels.size(); i++) {
            if (pixels[i] < 0) continue;
            auto const& c = r.palette[pixels[i]];
            data[i * 4] = c.r, data[i * 4 + 1] = c.g, data[i * 4 + 2] = c.b, data[i * 4 + 3] = 255;
        }
        options.live->show(r.width, r.height, std::move(data), false);
        if (rank < kPaint) return;
        // Then it is painted once more, one color after the other, the largest first.
        std::vector<size_t> size(r.palette.size());
        std::vector<int> order;
        for (size_t i = 0; i < pixels.size(); i++) {
            if (pixels[i] >= 0) size[pixels[i]]++, order.push_back(static_cast<int>(i));
        }
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return std::pair(size[pixels[a]], pixels[a]) > std::pair(size[pixels[b]], pixels[b]); });
        std::lock_guard hold(options.live->lock);
        options.live->order = std::move(order);
    }

    Result attempt(Prepared& prepared, int detail, Options const& wanted, bool thorough, Meter meter = {}) {
        auto options = wanted;
        // With small pixels the steps do not show, and looking for slopes would take long.
        options.slopes = options.slopes && detail <= 256;
        Result out;
        if (!prepared.make(detail, options, out)) return out;
        auto const& originals = prepared.originals(detail);
        out.pixels = out.pictures[0];
        showLive(options, out, out.pixels, thorough ? kPaint : out.width);
        int colors = static_cast<int>(out.palette.size());
        if (options.simplify > 0) {
            std::vector<Lab> tones;
            for (auto const& c : out.palette) tones.push_back(toLab(c));
            if (options.slopes && (options.autoLevel > kManual ? options.autoLevel < (options.shapes ? 6.51f : 4) : options.simplify >= 7)) sharpen(out.pixels, out.width, out.height, tones, originals[0]), out.pictures = {out.pixels};
            auto const target = out.pixels;
            std::vector<std::vector<char>> lines(1);
            if (options.pixelArt) lines[0] = linesIn(target, out.width, out.height, tones);
            smooth(out.pictures, out.width, out.height, tones, originals, options.simplify * 0.006f, 0, options.pixelArt ? lines : std::vector<std::vector<char>>{});
            out.pixels = out.pictures[0];
            // Fewer details also make the rest easier to pack, which reveals more to drop.
            for (int round = 0; round < (thorough ? 3 : 1); round++) {
                out.rects = layered(out.pixels, out.width, out.height, colors, false, options.slopes, false, meter.part(round * .1, round * .1 + .1));
                if (!dropWeak(out, target, tones, options.simplify * 0.04f, lines[0])) break;
                out.pixels = draw(out);
            }
        }
        meter = meter.part(.3, 1);
        if (!thorough || !options.slopes) out.rects = layered(out.pixels, out.width, out.height, colors, thorough, options.slopes, false, meter.part(0, .85));
        else {
            std::array<std::vector<Rect>, 2> rects;
            parallel(2, [&](int n) { rects[n] = layered(out.pixels, out.width, out.height, colors, true, true, n == 1, n == 1 ? meter.part(0, .85) : Meter{}); });
            if (rects[1].size() < rects[0].size()) std::swap(rects[0], rects[1]);
            out.rects = std::move(rects[0]);
        }
        if (thorough) polishStill(out, polishFor(out.pixels.size()), meter.part(.85, 1));
        if (thorough && !options.pixelArt && options.simplify > 0 && !meter.stopped()) refine(out, originals[0], meter.part(.97, 1));
        if (thorough && options.slopes) fitSlopes(out);
        out.pictures = {out.pixels};
        out.delays = {0};
        finish(out, options);
        return out;
    }

    // The original at a fixed size, to compare results of any resolution with.
    struct Reference {
        int width = 0, height = 0;
        bool sharp = false;  // large enough to judge small text
        bool movie = false;
        std::vector<Lab> colors;
        std::vector<char> solid;

        explicit Reference(Image const& image, int size = 400) {
            double ratio = std::min(1.0, static_cast<double>(size) / std::max(image.width, image.height));
            auto view = resample(image, std::max(1, static_cast<int>(image.width * ratio)), std::max(1, static_cast<int>(image.height * ratio)));
            width = view.width, height = view.height, sharp = size > 400;
            for (size_t i = 0; i < view.rgba.size(); i += 4) {
                colors.push_back(toLab({view.rgba[i], view.rgba[i + 1], view.rgba[i + 2]}));
                solid.push_back(view.rgba[i + 3] >= 128);
            }
        }

        // Color distance, where a few large mistakes such as lost outlines count more than many tiny ones. 0 is identical.
        float error(Result const& result) const { return error(result, result.pixels); }
        float error(Result const& result, std::vector<int> const& picture) const {
            std::vector<Lab> tones;
            for (auto const& c : result.palette) tones.push_back(toLab(c));
            double sum = 0, count = 0;
            std::vector<int> columns(width);
            for (int x = 0; x < width; x++) columns[x] = (2 * x + 1) * result.width / (2 * width);
            for (int y = 0; y < height; y++) {
                int const* row = &picture[static_cast<size_t>((2 * y + 1) * result.height / (2 * height)) * result.width];
                for (int x = 0; x < width; x++) {
                    int p = row[columns[x]];
                    bool there = solid[y * width + x];
                    if (!there && p < 0) continue;
                    count++;
                    sum += there && p >= 0 ? distance(tones[p], colors[y * width + x]) : 0.25f;
                }
            }
            // A small character in a movie with nothing around it is not worth more than one with a background.
            if (movie && count) count = std::max(count, width * height / 2.);
            return count ? static_cast<float>(std::sqrt(sum / count)) : 0.f;
        }

        // The share of the picture whose color has nothing close to it in the palette. The error alone hardly
        // notices when a whole shade is gone, such as the shadows on skin.
        float lost(Result const& result) const {
            std::vector<Lab> tones;
            for (auto const& c : result.palette) tones.push_back(toLab(c));
            size_t count = 0, gone = 0;
            for (size_t i = 0; i < colors.size(); i += 3) {
                if (!solid[i]) continue;
                count++;
                gone += std::none_of(tones.begin(), tones.end(), [&](Lab const& c) { return distance(c, colors[i]) < .06f * .06f; });
            }
            return count ? static_cast<float>(gone) / count : 0.f;
        }
    };

    // Tries sizes, color counts and how much to simplify, and takes the best trade between likeness and objects.
    // The level says how many objects a certain gain in likeness is worth.
    // `spread` is how many objects of the whole movie stand behind one object of this frame.
    void choose(Image const& image, Prepared& prepared, Options& options, Reference const& reference, double spread, Meter meter) {
        int longest = std::max(image.width, image.height);
        double worth = 400 * std::pow(1.6, std::clamp(options.autoLevel, -3.f, 10.f) - 1) / spread;
        // For shapes all levels choose from the same tries. So a higher one never ends up with less, as it could when each one looks
        // around its own first guess.
        bool const same = options.shapes && options.slopes && !reference.sharp && !reference.movie;
        bool rough = options.autoLevel < 4 || same, sharp = reference.sharp;
        int const most = std::min(longest, sharp ? kMostPixels : 256);
        struct Try {
            int detail, colors, simplify;
            double score = 0;
            int objects = 0;
        };
        auto run = [&](std::vector<Try>& tries, Meter part) {
            parallel(static_cast<int>(tries.size()), [&](int i) {
                tries[i].score = 1e9;
                if (part.stopped()) return;
                auto setup = options;
                setup.colors = tries[i].colors, setup.simplify = tries[i].simplify;
                auto result = attempt(prepared, tries[i].detail, setup, false);
                double objects = static_cast<double>(result.rects.size());
                tries[i].objects = static_cast<int>(result.rects.size());
                double const missing = !rough || !result.error.empty() ? 0 : 2 * std::max(0.f, reference.lost(result) - .08f);  // blurred edges are a few percent
                tries[i].score = result.error.empty() ? reference.error(result) / 0.05 * (rough && options.slopes ? std::max(1.f, reference.error(result) / 0.07f) : 1.f) + missing + objects / worth + (objects > options.maxObjects * 1.1 ? 1e6 + objects : 0) : 1e9;
            }, part);
            return *std::min_element(tries.begin(), tries.end(), [](Try const& a, Try const& b) { return a.score < b.score; });
        };
        std::vector<Try> tries;
        for (int detail : {256, 320, 400, 512, 640, 800, 1024}) {
            if (sharp && detail < longest) tries.push_back({detail, options.colors, 3});
        }
        if (sharp && longest <= most) tries.push_back({longest, options.colors, 3});
        for (int detail : {16, 24, 32, 40, 48, 64, 80, 96, 112, 128, 144, 160, 200, 256}) {
            if (sharp || detail >= longest) continue;
            for (int simplify : {4, 7}) tries.push_back({detail, 16, simplify});
            if (rough) tries.push_back({detail, 5, 10});
        }
        if (!sharp && longest <= 256) tries.push_back({longest, 16, 5}), tries.push_back({longest, 5, 7});
        if (same) {
            tries.clear();
            for (int detail : {16, 24, 32, 40, 48, 64, 80, 96, 112, 128, 144, 160, 176, 200, 226, 256}) {
                if (detail > longest) continue;
                for (int simplify : {4, 7, 10, 14, 20}) tries.push_back({detail, 24, simplify});
                if (detail <= 64) tries.push_back({detail, 5, 10}), tries.push_back({detail, 8, 20});
            }
            run(tries, meter);
            // The best try stays the same over a stretch of levels. Averaged over the levels around this one, the number rises evenly.
            double sum = 0;
            std::vector<Try> around;
            for (int n = -6; n <= 6; n++) {
                double const other = worth * std::pow(1.6, n / 4.);
                auto const& t = *std::min_element(tries.begin(), tries.end(), [&](Try const& a, Try const& b) { return a.score + a.objects * (1 / other - 1 / worth) < b.score + b.objects * (1 / other - 1 / worth); });
                sum += std::log(std::max(1, t.objects)) / 13;
                around.push_back(t);
            }
            // Adding shapes to a smaller start works better than taking many away.
            auto best = around[0];
            for (auto const& t : around) {
                if (t.objects <= std::exp(sum) * 1.05) best = t;
            }
            options.detail = best.detail, options.colors = best.colors, options.simplify = best.simplify;
            options.aim = std::min(options.maxObjects, static_cast<int>(std::min(std::exp(sum), options.autoLevel < 1 ? best.objects * 1.3 : 1e9) * .85));  // the proper way needs fewer than these quick tries
            return;
        }
        auto best = run(tries, meter.part(0, .3));
        std::vector<Try> closer{best};
        for (int colors : sharp ? std::vector<int>{} : std::vector<int>{3, 4, 6, 8, 12, 16, 20, 24, 32}) closer.push_back({best.detail, colors, best.simplify});
        if (!sharp) best = run(closer, meter.part(.3, .5));
        closer = {best};
        for (int simplify : rough ? std::vector<int>{4, 7, 10, 14, 20} : sharp ? std::vector<int>{1, 2, 4} : std::vector<int>{2, 4, 6, 7}) {
            for (double step : {0.88, 1.0, 1.13}) {
                if (sharp && step != 1 && simplify != 2) continue;
                int detail = std::clamp(static_cast<int>(std::lround(best.detail * step)), std::min(4, most), most);
                closer.push_back({detail, best.colors, simplify});
                if (rough && step == 1) {
                    for (int colors : {12, 24}) {
                        if (colors > best.colors) closer.push_back({detail, colors, simplify});
                    }
                }
            }
        }
        best = run(closer, meter.part(.5, 1));
        options.detail = best.detail;
        options.colors = best.colors;
        options.simplify = best.simplify;
    }

    // What frames from a to b have in common: the color most of them show, if it is never transparent.
    std::vector<int> common(std::vector<std::vector<int>> const& pictures, int a, int b) {
        if (b - a == 1) return pictures[a];
        std::vector<int> out(pictures[a].size());
        for (size_t i = 0; i < out.size(); i++) {
            int best = -1, lead = 0, count = 0;
            bool solid = true;
            for (int f = a; f < b; f++) {
                int p = pictures[f][i];
                solid &= p >= 0;
                if (!lead) best = p;
                lead += p == best ? 1 : -1;
            }
            for (int f = a; f < b; f++) count += pictures[f][i] == best;
            out[i] = !solid ? -1 : count * 2 > b - a ? best : kFree;
        }
        return out;
    }

    // Changes from the shared picture that hardly show are not worth an object in every frame.
    void ignoreSmallChanges(std::vector<int>& picture, std::vector<int> const& shared, int w, int h, std::vector<Lab> const& tones, float least, std::vector<char> const& lines) {
        std::vector<char> seen(picture.size());
        std::vector<int> patch;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || picture[start] == shared[start]) continue;
            patch.assign(1, start);
            seen[start] = 1;
            float change = 0;
            for (size_t n = 0; n < patch.size(); n++) {
                int i = patch[n], x = i % w, y = i / w;
                if (!lines.empty() && lines[i]) change += 1000.f;
                change += picture[i] >= 0 && shared[i] >= 0 ? apart(tones[picture[i]], tones[shared[i]]) : 1000.f;
                auto visit = [&](int next) {
                    if (seen[next] || picture[next] == shared[next]) return;
                    seen[next] = 1;
                    patch.push_back(next);
                };
                if (x) visit(i - 1);
                if (x + 1 < w) visit(i + 1);
                if (y) visit(i - w);
                if (y + 1 < h) visit(i + w);
            }
            if (change >= least) continue;
            for (int i : patch) picture[i] = shared[i];
        }
    }

    // One bit for each frame, for long movies.
    constexpr int kMostShared = 512;
    using Bits = unsigned _BitInt(kMostShared);
    int countBits(Bits bits) {
        std::array<uint64_t, kMostShared / 64> words;
        std::memcpy(words.data(), &bits, sizeof(words));
        int out = 0;
        for (uint64_t word : words) out += std::popcount(word);
        return out;
    }
    int countBoth(Bits const& a, Bits const& b) {
        std::array<uint64_t, kMostShared / 64> x, y;
        std::memcpy(x.data(), &a, sizeof(x)), std::memcpy(y.data(), &b, sizeof(y));
        int out = 0;
        for (size_t n = 0; n < x.size(); n++) out += std::popcount(x[n] & y[n]);
        return out;
    }
    bool touch(Bits const& a, Bits const& b) {
        std::array<uint64_t, kMostShared / 64> x, y;
        std::memcpy(x.data(), &a, sizeof(x)), std::memcpy(y.data(), &b, sizeof(y));
        uint64_t out = 0;
        for (size_t n = 0; n < x.size(); n++) out |= x[n] & y[n];
        return out != 0;
    }

    // A rectangle that stays for some frames in a row. Frames run in a circle, so `to` can be past the last one.
    struct Span {
        Box box;
        int level;
        int from, to;     // when it may be there
        int first, last;  // when it has to be there
        // Instead of the four above for objects that may come and go more than once: one bit for each frame.
        uint64_t may = 0, must = 0;
        Bits allows = 0, needs = 0;  // the same for more frames
        bool always(int frames) const { return allows ? countBits(allows) >= frames : may ? std::popcount(may) >= frames : to - from + 1 >= frames; }
    };
    constexpr int kMostScattered = 64;

    // Like cover(), but over all frames at once: takes the rectangle that covers the most in space and time first.
    std::vector<Span> coverOverTime(std::vector<std::vector<int>> const& levels, int width, Bounds const& bounds, int own, bool thorough, bool scattered, Tally& tally, double weight) {
        int const frames = static_cast<int>(levels.size()), x1 = bounds.x1, y1 = bounds.y1, x2 = bounds.x2, y2 = bounds.y2;
        std::vector<Span> out;
        if (x2 < 0 || tally.meter.stopped()) return out;
        int w = x2 - x1 + 1, h = y2 - y1 + 1;
        size_t const area = static_cast<size_t>(w) * h;
        std::vector<std::vector<char>> usable(frames), open(frames);
        std::vector<std::vector<int>> blocked(frames), prefix(frames);
        auto recount = [&](int f, int y) {
            int* row = &prefix[f][static_cast<size_t>(y) * (w + 1)];
            for (int x = 0; x < w; x++) row[x + 1] = row[x] + open[f][y * w + x];
        };
        size_t left = 0;
        for (int f = 0; f < frames; f++) {
            usable[f].resize(area), open[f].resize(area);
            blocked[f].resize(static_cast<size_t>(w + 1) * (h + 1)), prefix[f].resize(static_cast<size_t>(w + 1) * h);
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    int l = levels[f][(y + y1) * width + x + x1];
                    usable[f][y * w + x] = l >= own;
                    open[f][y * w + x] = l == own;
                    left += l == own;
                    auto* sums = &blocked[f][(y + 1) * (w + 1) + x + 1];
                    *sums = sums[-1] + sums[-(w + 1)] - sums[-(w + 1) - 1] + (l < own);
                }
                recount(f, y);
            }
        }
        auto fits = [&](int f, Box const& b) {
            auto const& s = blocked[f];
            int a = b.y * (w + 1), c = (b.y + b.h) * (w + 1);
            return s[c + b.x + b.w] - s[c + b.x] - s[a + b.x + b.w] + s[a + b.x] == 0;
        };

        // Candidates: what covers single frames well, and what fits into longer and longer stretches.
        std::set<std::array<int, 6>> known;
        std::vector<int> lengths;
        for (int length = 1; length < frames; length = std::max(length + 1, length * 3 / 2)) lengths.push_back(length);
        lengths.push_back(frames);
        std::vector<int> together(area);
        double steps = 0;
        for (int length : lengths) steps += length == frames ? 1 : (frames - 1) / std::max(1, length / 2) + 1;
        for (int length : lengths) {
            int step = std::max(1, length / 2);
            for (int start = 0; start < (length == frames ? 1 : frames); start += step) {
                tally.add(weight * .7 / steps);
                if (tally.meter.stopped()) return out;
                std::fill(together.begin(), together.end(), 1);
                for (int n = start; n < start + length; n++) {
                    char const *can = usable[n % frames].data(), *must = open[n % frames].data();
                    int* all = together.data();
                    for (size_t i = 0; i < area; i++) all[i] = can[i] ? std::min(all[i], must[i] ? 0 : 1) : -1;
                }
                for (int strategy = 0; strategy < (thorough && (length <= 3 || area * frames < 300000) ? 4 : 1); strategy++) {
                    for (auto const& b : coverOnce(together, w, h, 0, strategy)) {
                        int from = start, to = start + length - 1;
                        if (scattered) {
                            known.insert({b.x, b.y, b.w, b.h, 0, 0});
                            continue;
                        }
                        while (to - from + 1 < frames && fits((from + frames - 1) % frames, b)) {
                            if (--from < 0) from += frames, to += frames;
                        }
                        while (to - from + 1 < frames && fits((to + 1) % frames, b)) to++;
                        if (to - from + 1 == frames) from = 0, to = frames - 1;
                        known.insert({b.x, b.y, b.w, b.h, from, to});
                    }
                }
            }
        }
        std::vector<std::array<int, 6>> pool(known.begin(), known.end());
        // When a scattered one fits at all.
        std::vector<uint64_t> times64(scattered ? pool.size() : 0);
        for (size_t n = 0; n < times64.size(); n++) {
            for (int f = 0; f < frames; f++) times64[n] |= static_cast<uint64_t>(fits(f, {pool[n][0], pool[n][1], pool[n][2], pool[n][3]})) << f;
        }
        auto eachFrame = [&](int which, auto&& action) {
            if (scattered) {
                for (uint64_t bits = times64[which]; bits; bits &= bits - 1) action(std::countr_zero(bits));
            }
            else for (int n = pool[which][4]; n <= pool[which][5]; n++) action(n % frames);
        };
        auto gainOf = [&](int which) {
            auto const& c = pool[which];
            int gain = 0;
            eachFrame(which, [&](int f) {
                auto const& sums = prefix[f];
                for (int y = c[1]; y < c[1] + c[3]; y++) gain += sums[static_cast<size_t>(y) * (w + 1) + c[0] + c[2]] - sums[static_cast<size_t>(y) * (w + 1) + c[0]];
            });
            return gain;
        };
        std::priority_queue<std::pair<int, int>> queue;
        for (int n = 0; n < static_cast<int>(pool.size()); n++) queue.push({gainOf(n), -n});
        double const all = static_cast<double>(left);
        while (left && !queue.empty() && !tally.meter.stopped()) {
            auto [before, minus] = queue.top();
            queue.pop();
            auto const& c = pool[-minus];
            int gain = gainOf(-minus);  // others may have covered some of it by now
            if (!gain) continue;
            if (gain < before && !queue.empty() && gain < queue.top().first) {
                queue.push({gain, minus});
                continue;
            }
            eachFrame(-minus, [&](int f) {
                for (int y = c[1]; y < c[1] + c[3]; y++) clearStretch(&open[f][static_cast<size_t>(y) * w], &prefix[f][static_cast<size_t>(y) * (w + 1)], c[0], c[2], w);
            });
            left -= gain;
            tally.add(weight * .3 * gain / all);
            out.push_back({{c[0], c[1], c[2], c[3]}, own, c[4], c[5], c[4], c[5], scattered ? times64[-minus] : 0, scattered ? times64[-minus] : 0});
        }

        // Later ones can make earlier ones unnecessary, or needed for a shorter time.
        std::vector<std::vector<int>> times(frames, std::vector<int>(area));
        auto each = [&](Span const& s, int n, auto&& action) {
            for (int y = s.box.y; y < s.box.y + s.box.h; y++) {
                for (int x = s.box.x; x < s.box.x + s.box.w; x++) {
                    if (levels[n % frames][(y + y1) * width + x + x1] == own) action(times[n % frames][y * w + x]);
                }
            }
        };
        for (auto const& s : out) {
            for (uint64_t bits = s.may; bits; bits &= bits - 1) each(s, std::countr_zero(bits), [](int& t) { t++; });
            for (int n = s.from; !s.may && n <= s.to; n++) each(s, n, [](int& t) { t++; });
        }
        auto volume = [](Span const& s) { return static_cast<int64_t>(s.box.w) * s.box.h * (s.may ? std::popcount(s.may) : s.to - s.from + 1); };
        std::stable_sort(out.begin(), out.end(), [&](Span const& a, Span const& b) { return volume(a) < volume(b); });
        std::erase_if(out, [&](Span& s) {
            if (s.may) {
                uint64_t needed = 0;
                for (uint64_t bits = s.may; bits; bits &= bits - 1) {
                    bool here = false;
                    each(s, std::countr_zero(bits), [&](int& t) { here |= t < 2; });
                    if (here) needed |= bits & (~bits + 1);
                }
                if (needed && s.always(frames)) return false;  // costs no group
                for (uint64_t bits = s.may & ~needed; bits; bits &= bits - 1) each(s, std::countr_zero(bits), [](int& t) { t--; });
                s.must = needed;
                return !needed;
            }
            int first = -1, last = -1;
            for (int n = s.from; n <= s.to; n++) {
                bool needed = false;
                each(s, n, [&](int& t) { needed |= t < 2; });
                if (needed) first = first < 0 ? n : first, last = n;
            }
            bool all = first >= 0 && s.always(frames);
            for (int n = s.from; n <= s.to && !all; n++) {
                if (first < 0 || n < first || n > last) each(s, n, [](int& t) { t--; });
            }
            if (!all) s.first = first, s.last = last;
            return first < 0;
        });
        for (auto& s : out) s.box.x += x1, s.box.y += y1;
        return out;
    }

    // Every set of objects that comes and goes together costs a group and two triggers, so objects share few stretches of time.
    void shareTimes(Result& out, std::vector<Span> const& spans, std::vector<int> const& colorOf) {
        int frames = static_cast<int>(out.pictures.size());
        out.sets = {std::vector<char>(frames, 1)};
        out.rects.clear();
        auto place = [&](Span const& s, int set) { out.rects.push_back({s.box.x, s.box.y, s.box.w, s.box.h, colorOf[s.level], s.level, set}); };
        std::vector<Span const*> open;
        for (auto const& s : spans) {
            if (s.always(frames)) place(s, 0);
            else open.push_back(&s);
        }
        // counts[a, b]: how many objects could be there exactly from a to b. For one object, these form a rectangle.
        int rows = frames + 1, columns = frames * 2 + 1;
        std::vector<int> changes(static_cast<size_t>(rows) * columns);
        auto mark = [&](Span const& s, int by) {
            for (int shift : {0, frames}) {
                int a1 = std::max(0, s.from - shift), a2 = std::min(frames - 1, s.first - shift), b1 = s.last - shift, b2 = s.to - shift;
                if (a1 > a2 || b1 < 0) continue;
                changes[a1 * columns + b1] += by, changes[a1 * columns + b2 + 1] -= by;
                changes[(a2 + 1) * columns + b1] -= by, changes[(a2 + 1) * columns + b2 + 1] += by;
            }
        };
        // Whether [a, b] suits an object, turned once around the circle if needed. Returns the shift, or -1.
        auto inside = [&](Span const& s, int a, int b) {
            for (int shift : {0, frames}) {
                if (a + shift >= s.from && b + shift <= s.to) return shift;
            }
            return -1;
        };
        for (auto s : open) mark(*s, 1);
        std::vector<std::pair<int, int>> chosen;
        std::vector<int> counts(changes.size());
        while (!open.empty()) {
            int most = 0, a = 0, b = 0;
            for (int y = 0; y < frames; y++) {
                for (int x = 0, row = 0; x < columns; x++) {
                    row += changes[y * columns + x];
                    int here = counts[y * columns + x] = row + (y ? counts[(y - 1) * columns + x] : 0);
                    if (here > most) most = here, a = y, b = x;
                }
            }
            if (most < 2) break;
            chosen.push_back({a, b});
            std::erase_if(open, [&](Span const* s) {
                int shift = inside(*s, a, b);
                if (shift < 0 || a + shift > s->first || b + shift < s->last) return false;
                place(*s, static_cast<int>(chosen.size()));
                mark(*s, -1);
                return true;
            });
        }
        for (auto s : open) {
            // Two objects at times that exist already are cheaper than one object and two triggers.
            int one = -1, reach = -1, two = -1;
            for (int n = 0; n < static_cast<int>(chosen.size()); n++) {
                int shift = inside(*s, chosen[n].first, chosen[n].second);
                if (shift >= 0 && chosen[n].first + shift <= s->first && chosen[n].second + shift > reach) one = n, reach = chosen[n].second + shift;
            }
            for (int n = 0; one >= 0 && n < static_cast<int>(chosen.size()); n++) {
                int shift = inside(*s, chosen[n].first, chosen[n].second);
                if (shift >= 0 && chosen[n].first + shift <= reach + 1 && chosen[n].second + shift >= s->last) two = n;
            }
            if (two >= 0) place(*s, one + 1), place(*s, two + 1);
            else {
                chosen.push_back({s->first, s->last});
                place(*s, static_cast<int>(chosen.size()));
            }
        }
        for (auto [a, b] : chosen) {
            std::vector<char> visible(frames);
            for (int n = a; n <= b; n++) visible[n % frames] = 1;
            out.sets.push_back(std::move(visible));
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // What toggling a set costs. `timeline` says which of the different frames is shown at each step.
    int togglesOf(Bits visible, std::vector<int> const& timeline) {
        int out = !(visible >> timeline[0] & 1);
        for (size_t f = 0; f < timeline.size(); f++) out += (visible >> timeline[f] & 1) != (visible >> timeline[(f + 1) % timeline.size()] & 1);
        return out;
    }

    // An object can be in 10 groups: one for the whole picture, and one if dense areas are spread with Move triggers.
    constexpr int kMostHiders = 8;

    // Gives every object exactly the times it needs, made from few groups that hide things.
    void shareHiders(Result& out, std::vector<Span> const& spans, std::vector<int> const& colorOf, std::vector<int> const& timeline) {
        int const frames = static_cast<int>(out.pictures.size());
        Bits const whole = frames == kMostShared ? ~Bits(0) : (Bits(1) << frames) - 1;
        out.rects.clear();
        struct Kind {
            Bits must, need;  // when it has to be there and when it has to be hidden
            std::vector<Span const*> list;
            std::vector<int> hiders;
        };
        std::map<std::pair<Bits, Bits>, std::vector<Span const*>> known;
        std::vector<Span const*> always;
        for (auto const& s : spans) {
            if (s.always(frames)) always.push_back(&s);
            else {
                Bits must = s.allows ? s.needs : Bits(s.must), may = s.allows ? s.allows : Bits(s.may);
                for (int n = s.from; !s.may && !s.allows && n <= s.to; n++) may |= Bits(1) << n % frames;
                for (int n = s.first; !s.may && !s.allows && n <= s.last; n++) must |= Bits(1) << n % frames;
                known[{must, whole & ~may}].push_back(&s);
            }
        }
        std::vector<Kind> kinds;
        for (auto& [times, list] : known) kinds.push_back({times.first, times.second, std::move(list), {}});

        // Single frames are the cheapest. Longer stretches are for objects that are hidden most of the time.
        std::vector<Bits> pool;
        for (int f = 0; f < frames; f++) pool.push_back(Bits(1) << f);
        for (int length = 2; length < frames; length *= 2) {
            for (int start = 0; start < frames; start += length / 2) {
                Bits bits = 0;
                for (int n = 0; n < length; n++) bits |= Bits(1) << (start + n) % frames;
                pool.push_back(bits);
            }
        }
        std::vector<char> gone(pool.size());
        // How the search for one went: what was left before each step, and how much the best group took away.
        struct Way {
            std::vector<std::pair<Bits, int>> steps;
        };
        auto goOn = [&](Kind const& kind, Bits left, std::vector<int>& picked, Way* way) {
            while (left) {
                int best = -1, most = 0;
                for (int n = 0; n < static_cast<int>(pool.size()); n++) {
                    if (gone[n] || touch(pool[n], kind.must)) continue;
                    if (int count = countBoth(pool[n], left); count > most) most = count, best = n;
                }
                if (way) way->steps.push_back({left, most});
                if (best < 0) return false;
                left &= ~pool[best];
                picked.push_back(best);
                if (left && picked.size() >= kMostHiders) return false;
            }
            return true;
        };
        auto cover = [&](Kind const& kind, std::vector<int>& picked, Way* way = nullptr) {
            picked.clear();
            if (way) way->steps.clear();
            return goOn(kind, kind.need, picked, way);
        };
        // Whether one that cannot be covered yet could be with one more group, which would be the last. Until that one is the best
        // choice, everything goes the way it went before.
        auto coverWith = [&](Kind const& kind, Way const& way, Bits const& more) {
            if (touch(more, kind.must)) return false;
            for (size_t n = 0; n < way.steps.size(); n++) {
                auto const& [left, most] = way.steps[n];
                if (countBoth(more, left) <= most) continue;
                Bits const rest = left & ~more;
                if (rest && n + 1 >= kMostHiders) return false;
                std::vector<int> picked(n + 1);
                return goOn(kind, rest, picked, nullptr);
            }
            return false;
        };
        auto priceOf = [&](Bits hidden) { return togglesOf(whole & ~hidden, timeline); };
        auto price = [&](int n) { return priceOf(pool[n]); };
        std::vector<int> hard;  // these come and go too often
        std::vector<Way> ways(kinds.size());
        // Looks again at some of them and returns those that still cannot be covered.
        auto stillHard = [&](std::vector<int> const& list) {
            std::vector<char> fine(list.size());
            ways.resize(kinds.size());
            parallel(static_cast<int>(list.size()), [&](int n) { fine[n] = cover(kinds[list[n]], kinds[list[n]].hiders, &ways[list[n]]); });
            std::vector<int> out;
            for (size_t n = 0; n < list.size(); n++) {
                if (!fine[n]) out.push_back(list[n]);
            }
            return out;
        };
        for (int k = 0; k < static_cast<int>(kinds.size()); k++) hard.push_back(k);
        hard = stillHard(hard);
        // A group made for them pays off if it helps many of them. The others become two objects that take turns.
        while (!hard.empty()) {
            Bits best = 0;
            double most = 0;
            int const step = std::max<int>(1, static_cast<int>(hard.size()) / 40);
            std::vector<Bits> wanted;
            for (size_t n = 0; n < hard.size(); n += step) wanted.push_back(kinds[hard[n]].need), wanted.push_back(whole & ~kinds[hard[n]].must);
            std::vector<double> values(wanted.size());
            parallel(static_cast<int>(wanted.size()), [&](int n) {
                size_t helped = 0;
                for (int k : hard) helped += coverWith(kinds[k], ways[k], wanted[n]) ? kinds[k].list.size() : 0;
                values[n] = static_cast<double>(helped) / priceOf(wanted[n]);
            });
            for (size_t n = 0; n < wanted.size(); n++) {
                if (values[n] > most) most = values[n], best = wanted[n];
            }
            if (most > 1) {
                pool.push_back(best), gone.push_back(0);
                hard = stillHard(hard);
                continue;
            }
            std::vector<int> next;
            for (int k : hard) {
                Kind late = kinds[k];
                Bits half = 0;
                int const all = countBits(late.must);
                for (int f = 0, seen = 0; f < frames && seen < all / 2; f++) {
                    if (late.must >> f & 1) half |= Bits(1) << f, seen++;
                }
                if (!half) {
                    kinds[k].hiders = {static_cast<int>(pool.size())};
                    pool.push_back(late.need), gone.push_back(0);
                    continue;
                }
                // Each is hidden while the other one has to be there, which leaves fewer and longer gaps.
                Bits early = 0;
                for (int f = 0; f < frames && (early & half) != half; f++) early |= Bits(1) << f;
                kinds[k].must = half, kinds[k].need |= whole & ~early;
                late.must &= ~half, late.need |= early;
                late.hiders.clear();
                kinds.push_back(std::move(late));
                next.push_back(k), next.push_back(static_cast<int>(kinds.size()) - 1);
            }
            hard = stillHard(next);
        }
        // Leaves out what the others can do as well, the most expensive first.
        std::vector<int> order(pool.size());
        for (int n = 0; n < static_cast<int>(order.size()); n++) order[n] = n;
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return std::pair(price(a), countBits(pool[a])) > std::pair(price(b), countBits(pool[b])); });
        for (int n : order) {
            gone[n] = 1;
            std::vector<std::pair<Kind*, std::vector<int>>> changed;
            for (auto& kind : kinds) {
                if (std::find(kind.hiders.begin(), kind.hiders.end(), n) != kind.hiders.end()) changed.push_back({&kind, {}});
            }
            std::atomic<bool> fine = true;
            parallel(static_cast<int>(changed.size()), [&](int m) {
                if (fine && !cover(*changed[m].first, changed[m].second)) fine = false;
            });
            if (!fine) gone[n] = 0;
            else for (auto& [kind, other] : changed) kind->hiders = std::move(other);
        }

        std::vector<int> number(pool.size(), -1);
        out.hiders.clear(), out.hidersOf = {{}}, out.sets = {std::vector<char>(frames, 1)};
        auto place = [&](Span const& s, int set) { out.rects.push_back({s.box.x, s.box.y, s.box.w, s.box.h, colorOf[s.level], s.level, set}); };
        for (auto s : always) place(*s, 0);
        std::map<std::vector<int>, int> sets;
        for (auto& kind : kinds) {
            std::sort(kind.hiders.begin(), kind.hiders.end());
            auto [it, fresh] = sets.try_emplace(kind.hiders, static_cast<int>(out.sets.size()));
            if (fresh) {
                out.sets.emplace_back(frames, 1), out.hidersOf.emplace_back();
                for (int n : kind.hiders) {
                    if (number[n] < 0) {
                        number[n] = static_cast<int>(out.hiders.size());
                        out.hiders.emplace_back(frames);
                        for (int f = 0; f < frames; f++) out.hiders.back()[f] = pool[n] >> f & 1;
                    }
                    out.hidersOf.back().push_back(number[n]);
                    for (int f = 0; f < frames; f++) out.sets.back()[f] &= !(pool[n] >> f & 1);
                }
            }
            for (auto s : kind.list) place(*s, it->second);
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // One trigger starts everything, one starts the loop, and each frame has one that toggles what changes.
    void countTriggers(Result& out, std::vector<int> const& timeline) {
        size_t const steps = timeline.size();
        out.triggers = static_cast<int>(steps) + 2;
        for (auto const& hidden : out.hiders) {
            out.triggers += hidden[timeline[0]];
            for (size_t f = 0; f < steps; f++) out.triggers += hidden[timeline[f]] != hidden[timeline[(f + 1) % steps]];
        }
    }

    // An object on its way to the final result. Every one has a height of its own, whatever its color.
    struct Piece {
        Box box;
        int color;
        double z;
        Bits times;       // when it is there
        Bits spare = 0;   // when it could be there as well without being seen
        bool gone = false;
    };

    // Joins objects wherever two of one color can become a single one, at any height and across frames. Each step keeps
    // every pixel of every frame as it is. Between such steps objects change their shape for free, which opens new ways.
    struct Polish {
        std::vector<Piece>& pieces;
        std::vector<std::vector<int>> const& pictures;
        int w, h;
        std::vector<Stack> stacks;  // for each pixel of each frame, from the bottom up
        double work = 0;
        uint32_t seed = 12345;

        Polish(std::vector<Piece>& all, std::vector<std::vector<int>> const& frames, int width, int height) : pieces(all), pictures(frames), w(width), h(height) {
            stacks.resize(frames.size() * w * h);
            for (int n = 0; n < static_cast<int>(pieces.size()); n++) add(n);
        }
        uint32_t random(uint32_t below) {
            seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
            return seed % below;
        }

        // Stops as soon as the action returns false.
        template <class Action>
        bool eachCell(Box const& box, Bits times, Action&& action) {
            bool fine = true;
            std::array<uint64_t, kMostShared / 64> words;
            std::memcpy(words.data(), &times, sizeof(words));
            for (size_t word = 0; word < words.size(); word++) {
                for (uint64_t bits = words[word]; bits && fine; bits &= bits - 1) {
                    int const f = static_cast<int>(word * 64) + std::countr_zero(bits);
                    if (f >= static_cast<int>(pictures.size())) return fine;
                    size_t const base = static_cast<size_t>(f) * w * h;
                    if (box.turned) {
                        eachPixel(box, [&](int x, int y) { fine = fine && action(base + y * w + x, f, y * w + x); });
                        continue;
                    }
                    size_t seen = 0;
                    for (int y = box.y; y < box.y + box.h && fine; y++) {
                        for (int x = box.x; x < box.x + box.w && fine; x++) seen++, fine = action(base + y * w + x, f, y * w + x);
                    }
                    work += static_cast<double>(seen);
                }
            }
            return fine;
        }
        void add(int n) {
            eachCell(pieces[n].box, pieces[n].times, [&](size_t cell, int, int) {
                auto& stack = stacks[cell];
                auto at = stack.end();
                // The same height happens. Then their number decides, here as well as in the final order.
                while (at != stack.begin() && (pieces[at[-1]].z > pieces[n].z || (pieces[at[-1]].z == pieces[n].z && at[-1] > n))) --at;
                stack.insert(at, n);
                return true;
            });
        }
        void take(int n) {
            eachCell(pieces[n].box, pieces[n].times, [&](size_t cell, int, int) {
                auto& stack = stacks[cell];
                stack.remove(n);
                return true;
            });
        }
        // Whether the pixel would look different without it.
        bool needed(size_t cell, int n) const {
            auto const& stack = stacks[cell];
            return stack.back() == n && (stack.size() < 2 || pieces[stack[stack.size() - 2]].color != pieces[n].color);
        }
        // Finds a height at which such an object could take the place of a and b.
        bool fits(Box const& box, Bits times, int color, int a, int b, double& z) {
            constexpr double kFar = 1e18;
            double low = -kFar, high = kFar;
            if (!eachCell(box, times, [&](size_t cell, int f, int i) {
                int want = pictures[f][i];
                if (want < 0) return false;
                auto const& stack = stacks[cell];
                int top = static_cast<int>(stack.size()) - 1;
                while (top >= 0 && (stack[top] == a || stack[top] == b)) top--;
                if (want == color) {
                    if (top >= 0 && pieces[stack[top]].color != color) low = std::max(low, pieces[stack[top]].z);
                }
                else high = std::min(high, pieces[stack[top]].z);
                return low < high;
            })) return false;
            double old = pieces[a].z;
            if (old > low && old < high) z = old;
            else if (low <= -kFar && high >= kFar) z = 0;
            else z = low <= -kFar ? high - 1 : high >= kFar ? low + 1 : low + (high - low) / 2;
            return z > low && z < high;
        }
        // Makes it as small and as short as what it is needed for. Without any need, it goes.
        bool shrink(int n) {
            auto& p = pieces[n];
            int x1 = w, y1 = h, x2 = -1, y2 = -1, last = -1;
            Bits times = 0;
            eachCell(p.box, p.times, [&](size_t cell, int f, int i) {
                if (!needed(cell, n)) return true;
                int const y = i / w, x = i - y * w;
                x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                if (f != last) times |= Bits(1) << f, last = f;
                return true;
            });
            if (x2 < 0) {
                take(n), p.gone = true;
                return true;
            }
            Box box = p.box;
            if (!box.turned) box = {x1, y1, x2 - x1 + 1, y2 - y1 + 1};
            if (times != p.times || box.x != p.box.x || box.y != p.box.y || box.w != p.box.w || box.h != p.box.h) take(n), p.box = box, p.times = times, add(n);
            return false;
        }
        void around(int n, std::vector<int>& out) {
            out.clear();
            eachCell(pieces[n].box, pieces[n].times, [&](size_t cell, int, int) {
                for (int other : stacks[cell]) {
                    if (other != n && (out.empty() || out.back() != other)) out.push_back(other);
                }
                return true;
            });
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
        }
        static Box both(Box const& a, Box const& b) {
            int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
            return {x, y, std::max(a.x + a.w, b.x + b.w) - x, std::max(a.y + a.h, b.y + b.h) - y};
        }

        void run(double budget, Meter meter) {
            std::vector<int> touching;
            auto settle = [&](int n) {
                around(n, touching);
                auto const others = touching;
                for (int other : others) shrink(other);
            };
            while (work < budget && !meter.stopped()) {
                // Heights get close to each other, so they are spread out again.
                std::vector<int> order;
                for (int n = 0; n < static_cast<int>(pieces.size()); n++) {
                    if (!pieces[n].gone) order.push_back(n);
                }
                std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return pieces[a].z < pieces[b].z; });
                double before = 0, z = 0;
                for (int n : order) {
                    if (pieces[n].z != before) before = pieces[n].z, z++;
                    pieces[n].z = z;
                }
                std::map<int, std::vector<int>> colors;
                for (int n : order) {
                    if (!pieces[n].box.turned) colors[pieces[n].color].push_back(n);
                }
                for (size_t n = order.size(); n > 1; n--) std::swap(order[n - 1], order[random(static_cast<uint32_t>(n))]);
                for (int a : order) {
                    if (work >= budget || meter.stopped()) break;
                    if (pieces[a].gone || pieces[a].box.turned) continue;
                    if (shrink(a)) continue;
                    // The closest ones of its color.
                    std::vector<std::pair<int, int>> close;
                    for (int b : colors[pieces[a].color]) {
                        if (b == a || pieces[b].gone) continue;
                        auto const &p = pieces[a].box, &q = pieces[b].box;
                        auto box = both(p, q);
                        int waste = box.w * box.h - p.w * p.h - q.w * q.h;
                        close.push_back({waste, b});
                    }
                    size_t const tries = std::min<size_t>(close.size(), 14);
                    std::partial_sort(close.begin(), close.begin() + tries, close.end());
                    bool joined = false;
                    for (size_t n = 0; n < tries && !joined; n++) {
                        int b = close[n].second;
                        auto box = both(pieces[a].box, pieces[b].box);
                        Bits times = pieces[a].times | pieces[b].times;
                        double height = 0;
                        if (!fits(box, times, pieces[a].color, a, b, height)) continue;
                        take(a), take(b);
                        pieces[b].gone = true;
                        pieces[a].box = box, pieces[a].times = times, pieces[a].z = height;
                        add(a);
                        settle(a);
                        joined = true;
                    }
                    if (joined) continue;
                    // No luck: grow into some direction, and let the others give way.
                    Box best = pieces[a].box;
                    double height = pieces[a].z;
                    int const side = static_cast<int>(random(4));
                    for (int step = 1; step <= 64; step *= 2) {
                        Box box = best;
                        if (side == 0) box.x -= step, box.w += step;
                        if (side == 1) box.w += step;
                        if (side == 2) box.y -= step, box.h += step;
                        if (side == 3) box.h += step;
                        double z2 = 0;
                        if (box.x < 0 || box.y < 0 || box.x + box.w > w || box.y + box.h > h || !fits(box, pieces[a].times, pieces[a].color, a, a, z2)) break;
                        best = box, height = z2;
                    }
                    if (best.w != pieces[a].box.w || best.h != pieces[a].box.h) {
                        take(a);
                        pieces[a].box = best, pieces[a].z = height;
                        add(a);
                        settle(a);
                    }
                }
                meter.set(work / budget);
            }
            for (int n = 0; n < static_cast<int>(pieces.size()); n++) {
                if (!pieces[n].gone) shrink(n);
            }
            std::erase_if(pieces, [](Piece const& p) { return p.gone; });
        }
    };

    std::vector<Piece> piecesOf(Result const& out) {
        std::vector<Piece> pieces;
        for (auto const& r : out.rects) {
            Bits times = out.sets.empty() ? Bits(1) : Bits(0);
            for (size_t f = 0; !out.sets.empty() && f < out.sets[r.set].size(); f++) times |= Bits(out.sets[r.set][f] != 0) << f;
            pieces.push_back({{r.x, r.y, r.w, r.h, r.turned}, r.color, static_cast<double>(r.layer), times});
        }
        return pieces;
    }

    // Gives rectangles, which come from the bottom up, layers. Only what really overlaps needs an order.
    void setLayers(std::vector<Rect>& rects, int w, int h) {
        std::vector<int> top(static_cast<size_t>(w) * h);
        for (auto& r : rects) {
            r.layer = 0;
            // Turned ones also touch the pixels next to them.
            auto touched = [&](auto&& action) {
                Rect wide = r;
                if (wide.turned) wide.x--, wide.y--, wide.w += 2, wide.h += 2;
                eachPixel(wide, [&](int x, int y) {
                    if (x >= 0 && y >= 0 && x < w && y < h) action(top[y * w + x]);
                });
            };
            touched([&](int& t) { r.layer = std::max(r.layer, t); });
            touched([&](int& t) { t = r.layer + 1; });
        }
        std::stable_sort(rects.begin(), rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // The color of an area. Where most of it is flat, that one color is it, or a bit of a dark line would make white turn gray.
    Lab mainColor(std::vector<Lab> const& colors) {
        std::vector<float> parts(colors.size());
        auto middle = [&](float Lab::* part) {
            for (size_t i = 0; i < colors.size(); i++) parts[i] = colors[i].*part;
            std::nth_element(parts.begin(), parts.begin() + parts.size() / 2, parts.end());
            return parts[parts.size() / 2];
        };
        Lab const center{middle(&Lab::l), middle(&Lab::a), middle(&Lab::b)};
        Lab out;
        for (float close : {.02f, .06f, 9.f}) {
            double l = 0, a = 0, b = 0;
            size_t count = 0;
            for (auto const& c : colors) {
                if (distance(c, center) <= close * close) l += c.l, a += c.a, b += c.b, count++;
            }
            if (count * 2 < colors.size() || !count) continue;
            out = {static_cast<float>(l / count), static_cast<float>(a / count), static_cast<float>(b / count)};
            break;
        }
        return out;
    }

    // Every object can have a color of its own for free, so each one takes what fits the places where it can be seen. Its sides
    // move to where they come closest to the original. That brings a picture closer without any more objects.
    void refine(Result& out, std::vector<Lab> const& original, Meter meter) {
        constexpr float kHole = 1;
        int const w = out.width, h = out.height;
        auto& rects = out.rects;
        auto const solid = out.pixels;
        std::stable_sort(rects.begin(), rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
        std::vector<Lab> tones;
        for (auto const& r : rects) tones.push_back(toLab(out.palette[r.color]));
        std::vector<Stack> stacks(static_cast<size_t>(w) * h);  // from the bottom up
        for (int n = 0; n < static_cast<int>(rects.size()); n++) eachPixel(rects[n], [&](int x, int y) { stacks[y * w + x].push_back(n); });
        std::vector<Lab> visible;
        auto cost = [&](int i, int n) { return solid[i] < 0 ? n < 0 ? 0 : kHole : n < 0 ? kHole : distance(tones[n], original[i]); };
        // Takes away what hardly helps and puts it on top where the picture is furthest off. The number stays the same.
        uint32_t seed = 12345;
        auto random = [&](int below) {
            seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
            return static_cast<int>(seed % static_cast<uint32_t>(std::max(1, below)));
        };
        double work = 0;
        double const most = w * h > 150000 ? 0 : 8e8;
        auto moveSome = [&](int amount) {
            std::vector<std::array<double, 7>> sums(static_cast<size_t>(w + 1) * (h + 1));  // what it costs now, the colors, their squares, solid, clear
            std::vector<double> loss;
            std::vector<double> along(static_cast<size_t>(w) * h);
            for (int step = 0; step < amount && work < most && !meter.stopped(); step++) {
                loss.assign(rects.size(), 0);
                double total = 0;
                for (int y = 0; y < h; y++) {
                    std::array<double, 7> row{};
                    for (int x = 0; x < w; x++) {
                        int i = y * w + x;
                        auto const& stack = stacks[i];
                        int top = stack.empty() ? -1 : stack.back();
                        double now = cost(i, top);
                        if (top >= 0) loss[top] += cost(i, stack.size() > 1 ? stack[stack.size() - 2] : -1) - now;
                        along[i] = total += now;
                        row[0] += now;
                        if (auto const& o = original[i]; solid[i] >= 0) row[1] += o.l, row[2] += o.a, row[3] += o.b, row[4] += o.l * o.l + o.a * o.a + o.b * o.b, row[5]++;
                        else row[6]++;
                        for (int k = 0; k < 7; k++) sums[(y + 1) * (w + 1) + x + 1][k] = sums[y * (w + 1) + x + 1][k] + row[k];
                    }
                }
                work += w * h * 12.;
                // How much closer it gets with one more rectangle there, in its best color.
                auto gain = [&](Rect const& r) {
                    std::array<double, 7> in;
                    auto const &a = sums[r.y * (w + 1) + r.x], &b = sums[r.y * (w + 1) + r.x + r.w], &c = sums[(r.y + r.h) * (w + 1) + r.x], &e = sums[(r.y + r.h) * (w + 1) + r.x + r.w];
                    for (int k = 0; k < 7; k++) in[k] = e[k] - b[k] - c[k] + a[k];
                    if (in[5] < 1) return -1.;
                    return in[0] - (in[4] - (in[1] * in[1] + in[2] * in[2] + in[3] * in[3]) / in[5]) - in[6] * kHole;
                };
                Rect best{0, 0, 1, 1};
                double top = 0;
                for (int start = 0; start < 24; start++) {
                    int i = static_cast<int>(std::lower_bound(along.begin(), along.end(), total * random(1 << 20) / (1 << 20)) - along.begin());
                    i = std::min(i, w * h - 1);
                    Rect r{i % w, i / w, 1, 1};
                    double now = gain(r);
                    for (bool better = true; better;) {
                        better = false;
                        Rect next = r;
                        for (int side = 0; side < 4; side++) {
                            for (int by : {-2, -1, 1, 2, 4, 8, 16}) {
                                Rect t = r;
                                if (side == 0) t.x -= by;
                                if (side == 2) t.y -= by;
                                (side < 2 ? t.w : t.h) += by;
                                if (t.w < 1 || t.h < 1 || t.x < 0 || t.y < 0 || t.x + t.w > w || t.y + t.h > h) continue;
                                if (double g = gain(t); g > now + 1e-7) now = g, next = t, better = true;
                            }
                        }
                        r = next;
                    }
                    if (now > top) top = now, best = r;
                }
                work += 24 * 6 * 28 * 10;
                int weak = static_cast<int>(std::min_element(loss.begin(), loss.end()) - loss.begin());
                if (top < loss[weak] * 1.1 + 1e-4) {
                    if (step > 8) break;
                    continue;
                }
                // The new one takes the number of the old one, so everything above that moves down by one.
                eachPixel(rects[weak], [&](int x, int y) { stacks[y * w + x].remove(weak); });
                int const last = static_cast<int>(rects.size()) - 1;
                for (auto& stack : stacks) {
                    for (int& n : stack) n -= n > weak;
                }
                work += w * h * 4.;
                rects.erase(rects.begin() + weak), tones.erase(tones.begin() + weak);
                best.color = 0;
                rects.push_back(best);
                double l = 0, a = 0, b = 0, count = 0;
                eachPixel(best, [&](int x, int y) {
                    if (int i = y * w + x; solid[i] >= 0) l += original[i].l, a += original[i].a, b += original[i].b, count++;
                });
                tones.push_back({static_cast<float>(l / count), static_cast<float>(a / count), static_cast<float>(b / count)});
                eachPixel(best, [&](int x, int y) { stacks[y * w + x].push_back(last); });
            }
        };
        constexpr int rounds = 6;
        for (int round = 0; round < rounds && !meter.stopped(); round++) {
            meter.set(static_cast<double>(round) / rounds);
            bool changed = false;
            if (most > 0 && (round == 2 || round == 4)) moveSome(static_cast<int>(rects.size() / 2)), changed = true;
            for (int n = 0; n < static_cast<int>(rects.size()); n++) {
                auto& r = rects[n];
                visible.clear();
                eachPixel(r, [&](int x, int y) {
                    int i = y * w + x;
                    if (stacks[i].back() == n && solid[i] >= 0) visible.push_back(original[i]);
                });
                if (!visible.empty()) tones[n] = toLab(fromHsv(toHsv(fromLab(mainColor(visible)))));
                if (r.turned) continue;
                for (int side = 0; side < 4; side++) {
                    int best = 0;
                    float least = -1e-4f;
                    for (int by : {-4, -2, -1, 1, 2, 4}) {
                        int const size = side < 2 ? r.w : r.h;
                        if (size + by < 1) continue;
                        // The strip that comes or goes.
                        Rect s = r;
                        int const wide = std::abs(by);
                        if (side == 0) s.x = by > 0 ? r.x - wide : r.x, s.w = wide;
                        if (side == 1) s.x = by > 0 ? r.x + r.w : r.x + r.w - wide, s.w = wide;
                        if (side == 2) s.y = by > 0 ? r.y - wide : r.y, s.h = wide;
                        if (side == 3) s.y = by > 0 ? r.y + r.h : r.y + r.h - wide, s.h = wide;
                        if (s.x < 0 || s.y < 0 || s.x + s.w > w || s.y + s.h > h) continue;
                        float change = 0;
                        eachPixel(s, [&](int x, int y) {
                            int i = y * w + x;
                            auto const& stack = stacks[i];
                            int top = stack.empty() ? -1 : stack.back();
                            if (by > 0 && top < n) change += cost(i, n) - cost(i, top);
                            if (by < 0 && top == n) change += cost(i, stack.size() > 1 ? stack[stack.size() - 2] : -1) - cost(i, n);
                        });
                        if (change < least) least = change, best = by;
                    }
                    if (!best) continue;
                    changed = true;
                    eachPixel(r, [&](int x, int y) { stacks[y * w + x].remove(n); });
                    if (side == 0) r.x -= best;
                    if (side == 2) r.y -= best;
                    (side < 2 ? r.w : r.h) += best;
                    eachPixel(r, [&](int x, int y) {
                        auto& stack = stacks[y * w + x];
                        stack.insert(std::lower_bound(stack.begin(), stack.end(), n), n);
                    });
                }
            }
            if (!changed && round) break;
        }
        std::vector<char> seen(rects.size());
        for (auto const& stack : stacks) {
            if (!stack.empty()) seen[stack.back()] = 1;
        }
        std::vector<Rect> kept;
        out.palette.clear(), out.tones.clear();
        std::map<std::array<int, 3>, int> known;
        for (size_t n = 0; n < rects.size(); n++) {
            if (!seen[n]) continue;
            auto tone = toHsv(fromLab(tones[n]));
            auto [it, fresh] = known.try_emplace({tone.h, tone.s, tone.v}, static_cast<int>(out.palette.size()));
            if (fresh) out.palette.push_back(fromHsv(tone)), out.tones.push_back(tone);
            kept.push_back(rects[n]);
            kept.back().color = it->second;
        }
        rects = std::move(kept);
        setLayers(rects, w, h);
        out.pixels = draw(out);
    }
    // For a still. Works on the rectangles before slopes get their exact ends.
    void polishStill(Result& out, double budget, Meter meter) {
        auto pieces = piecesOf(out);
        std::vector<std::vector<int>> const pictures{out.pixels};
        Polish polish{pieces, pictures, out.width, out.height};
        polish.run(budget, meter);
        std::stable_sort(pieces.begin(), pieces.end(), [](Piece const& a, Piece const& b) { return a.z < b.z; });
        std::vector<Rect> rects;
        for (auto const& p : pieces) rects.push_back({p.box.x, p.box.y, p.box.w, p.box.h, p.color, 0, 0, p.box.turned});
        setLayers(rects, out.width, out.height);        // Never trade a single pixel for fewer objects.
        std::swap(out.rects, rects);
        if (draw(out) != out.pixels) std::swap(out.rects, rects);
    }

    // For a movie of different frames.
    void polishMovie(Result& out, std::vector<int> const& timeline, double budget, Meter meter) {
        auto pieces = piecesOf(out);
        Polish polish{pieces, out.pictures, out.width, out.height};
        polish.run(budget, meter);
        if (meter.stopped()) return;
        std::stable_sort(pieces.begin(), pieces.end(), [](Piece const& a, Piece const& b) { return a.z < b.z; });
        Polish done{pieces, out.pictures, out.width, out.height};
        std::vector<Span> spans;
        std::vector<int> colorOf;
        int const frames = static_cast<int>(out.pictures.size());
        for (auto& p : pieces) {
            for (int f = 0; f < frames; f++) {
                if (p.times >> f & 1) continue;
                if (done.eachCell(p.box, Bits(1) << f, [&](size_t cell, int, int i) {
                    int want = out.pictures[f][i];
                    return want >= 0 && (want == p.color || done.pieces[done.stacks[cell].back()].z > p.z);
                })) p.spare |= Bits(1) << f;
            }
            Span s{p.box, static_cast<int>(colorOf.size()), 0, 0, 0, 0};
            s.needs = p.times, s.allows = p.times | p.spare;
            spans.push_back(s), colorOf.push_back(p.color);
        }
        shareHiders(out, spans, colorOf, timeline);
        countTriggers(out, timeline);
    }

    // Splits a movie into objects that each stay for as many frames as they fit.
    // The order of the colors is the same in all frames, which is what lets objects stay.
    // How objects may be there: in one stretch of time, or whenever they fit. Which one is cheaper depends on the movie.
    enum class Reuse { Unknown, Stretch, Scattered };

    void composeDifferent(Result& out, std::vector<int> const& timeline, std::vector<int> const& order, bool thorough, Reuse& reuse, Meter meter) {
        int frames = static_cast<int>(out.pictures.size()), w = out.width, h = out.height, count = static_cast<int>(order.size());
        std::vector<int> rank(out.palette.size()), colorOf(count * 2ull);
        for (int n = 0; n < count; n++) rank[order[n]] = n, colorOf[n] = colorOf[n + count] = order[n];
        auto build = [&](std::vector<std::vector<int>> const& levels, bool scattered, Meter part) {
            std::vector<std::vector<Span>> parts(count * 2ull);
            // The work for a color grows with the area it is spread over.
            std::vector<Bounds> bounds(count * 2ull, {w, h});
            for (auto const& level : levels) {
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) {
                        if (int l = level[static_cast<size_t>(y) * w + x]; l >= 0) bounds[l].add(x, y);
                    }
                }
            }
            auto weight = [&](int l) { return bounds[l].x2 < 0 ? 0. : (bounds[l].x2 - bounds[l].x1 + 1.) * (bounds[l].y2 - bounds[l].y1 + 1.); };
            Tally tally{part, 1e-9};
            for (int l = 0; l < count * 2; l++) tally.total += weight(l);
            parallel(count * 2, [&](int l) { parts[l] = coverOverTime(levels, w, bounds[l], l, thorough, scattered, tally, weight(l)); });
            std::vector<Span> spans;
            for (auto const& part : parts) spans.insert(spans.end(), part.begin(), part.end());
            if (frames <= kMostShared) shareHiders(out, spans, colorOf, timeline);
            else {
                shareTimes(out, spans, colorOf);
                out.hiders.clear(), out.hidersOf = {{}};
                for (size_t n = 1; n < out.sets.size(); n++) {
                    out.hidersOf.push_back({static_cast<int>(out.hiders.size())}), out.hiders.push_back(out.sets[n]);
                    for (char& c : out.hiders.back()) c = !c;
                }
            }
            countTriggers(out, timeline);
        };
        std::vector<std::vector<int>> levels(frames);
        for (int f = 0; f < frames; f++) {
            for (int p : out.pictures[f]) levels[f].push_back(p < 0 ? -1 : rank[p]);
        }
        // Objects that can come back later need fewer of them. In long movies hardly anything does.
        if (frames > kMostScattered) reuse = Reuse::Stretch;
        auto const first = thorough ? meter.part(0, .4) : meter;
        if (reuse == Reuse::Unknown) {
            build(levels, false, first.part(0, .5));
            auto other = out;
            build(levels, true, first.part(.5, 1));
            reuse = out.rects.size() + out.triggers <= other.rects.size() + other.triggers ? Reuse::Scattered : Reuse::Stretch;
            if (reuse == Reuse::Stretch) out = std::move(other);
        }
        else build(levels, reuse == Reuse::Scattered, first);
        bool const scattered = reuse == Reuse::Scattered;
        if (thorough) {
            auto plain = out;
            parallel(frames, [&](int f) { if (!meter.stopped()) levels[f] = movePatches(out.pictures[f], levels[f], w, h, count); }, meter.part(.4, .5));
            build(levels, scattered, meter.part(.5, .8));
            if (plain.rects.size() + plain.triggers <= out.rects.size() + out.triggers) out = std::move(plain);
            if (frames <= kMostShared && !meter.stopped()) {
                auto before = out;
                polishMovie(out, timeline, polishFor(static_cast<size_t>(w) * h * frames), meter.part(.8, 1));
                bool exact = !meter.stopped();
                for (int f = 0; f < frames && exact; f++) exact = draw(out, f) == out.pictures[f];
                if (!exact || before.rects.size() + before.triggers <= out.rects.size() + out.triggers) out = std::move(before);
            }
        }

        // Only what really overlaps needs an order, which keeps the game's Z order numbers small.
        std::vector<std::vector<int>> top(frames, std::vector<int>(static_cast<size_t>(w) * h));
        auto each = [&](Rect const& r, auto&& action) {
            for (int f = 0; f < frames; f++) {
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int x = r.x; x < r.x + r.w; x++) action(top[f][y * w + x]);
                }
            }
        };
        for (size_t from = 0, to = 0; from < out.rects.size(); from = to) {
            int layer = out.rects[from].layer;
            while (to < out.rects.size() && out.rects[to].layer == layer) to++;
            for (size_t i = from; i < to; i++) {
                int most = 0;
                each(out.rects[i], [&](int& t) { most = std::max(most, t); });
                out.rects[i].layer = most;
            }
            for (size_t i = from; i < to; i++) each(out.rects[i], [&](int& t) { t = std::max(t, out.rects[i].layer + 1); });
        }
        std::stable_sort(out.rects.begin(), out.rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    }

    // Many loops go back and forth or rest: a frame that comes again needs no new objects.
    void composeOverTime(Result& out, std::vector<int> const& order, bool thorough, Reuse& reuse, Meter meter) {
        std::vector<int> timeline;
        Result different;
        std::map<std::vector<int>, int> known;
        for (auto const& picture : out.pictures) {
            auto [it, fresh] = known.try_emplace(picture, static_cast<int>(different.pictures.size()));
            if (fresh) different.pictures.push_back(picture);
            timeline.push_back(it->second);
        }
        different.width = out.width, different.height = out.height, different.palette = out.palette;
        composeDifferent(different, timeline, order, thorough, reuse, meter);
        out.rects = std::move(different.rects), out.triggers = different.triggers;
        out.sets.clear();
        for (auto const& set : different.sets) {
            out.sets.emplace_back();
            for (int f : timeline) out.sets.back().push_back(set[f]);
        }
        out.hidersOf = different.hidersOf, out.hiders.clear();
        for (auto const& hidden : different.hiders) {
            out.hiders.emplace_back();
            for (int f : timeline) out.hiders.back().push_back(hidden[f]);
        }
    }

    // One order for all frames, found on a few of them.
    std::vector<int> orderOf(Result const& out, bool thorough) {
        int frames = static_cast<int>(out.pictures.size()), samples = std::min(frames, thorough ? 6 : 3);
        std::vector<int> tall;
        for (int n = 0; n < samples; n++) {
            auto const& picture = out.pictures[n * frames / samples];
            tall.insert(tall.end(), picture.begin(), picture.end());
            tall.insert(tall.end(), out.width, -1);  // nothing may reach from one frame into the next
        }
        int colors = static_cast<int>(out.palette.size());
        auto order = findOrder(tall, out.width, (out.height + 1) * samples, colors, thorough);
        for (int c = 0; c < colors; c++) {
            if (std::find(order.begin(), order.end(), c) == order.end()) order.push_back(c);
        }
        return order;
    }

    // Like dropWeak(): takes out what hardly shows and redraws the frames. What is there for longer may cost a little more in total.
    bool dropWeakOverTime(Result& out, std::vector<std::vector<int>> const& targets, std::vector<Lab> const& tones, float least, std::vector<std::vector<char>> const& lines) {
        int frames = static_cast<int>(out.pictures.size()), w = out.width;
        size_t const area = static_cast<size_t>(w) * out.height;
        std::vector<std::vector<int>> top(frames), under(frames);
        std::vector<std::vector<float>> losses(frames);
        parallel(frames, [&](int f) {
            top[f].assign(area, -1), under[f].assign(area, -1), losses[f].resize(out.rects.size());
            for (int n = 0; n < static_cast<int>(out.rects.size()); n++) {
                auto const& r = out.rects[n];
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int i = y * w + r.x; i < y * w + r.x + r.w; i++) under[f][i] = top[f][i], top[f][i] = n;
                }
            }
            for (size_t i = 0; i < area; i++) {
                int n = top[f][i];
                if (n < 0) continue;
                if (under[f][i] < 0) losses[f][n] += 1000.f;
                else if (int next = out.rects[under[f][i]].color, own = out.rects[n].color; next != own) {
                    if (!lines.empty() && lines[f][i] && own == targets[f][i]) losses[f][n] += 1000.f;
                    losses[f][n] += apart(tones[next], tones[targets[f][i]]) - apart(tones[own], tones[targets[f][i]]);
                }
            }
        });
        std::vector<std::pair<float, int>> weak;
        for (int n = 0; n < static_cast<int>(out.rects.size()); n++) {
            float loss = 0, stay = 0;
            for (int f = 0; f < frames; f++) loss += losses[f][n], stay += out.sets[out.rects[n].set][f];
            loss /= (1 + stay) / 2;
            if (loss < least) weak.push_back({loss, n});
        }
        std::sort(weak.begin(), weak.end());
        std::vector<char> gone(out.rects.size()), kept(out.rects.size());
        for (auto [loss, n] : weak) {
            if (kept[n]) continue;
            gone[n] = 1;
            auto const& r = out.rects[n];
            for (int f = 0; f < frames; f++) {
                if (!out.sets[r.set][f]) continue;
                for (int y = r.y; y < r.y + r.h; y++) {
                    for (int i = y * w + r.x; i < y * w + r.x + r.w; i++) {
                        // What it covered shows now, and what covered it would show something unknown.
                        if (top[f][i] == n) { if (under[f][i] >= 0) kept[under[f][i]] = 1; }
                        else if (under[f][i] == n) kept[top[f][i]] = 1;
                    }
                }
            }
        }
        if (weak.empty()) return false;
        std::vector<Rect> rest;
        for (size_t n = 0; n < gone.size(); n++) {
            if (!gone[n]) rest.push_back(out.rects[n]);
        }
        out.rects = std::move(rest);
        parallel(frames, [&](int f) { out.pictures[f] = draw(out, f); });
        return true;
    }

    // Frames that are the same become one longer frame.
    void joinFrames(Result& out, std::vector<std::vector<int>>& targets, std::vector<std::vector<char>>& lines) {
        for (size_t f = 1; f < out.pictures.size();) {
            if (out.pictures[f] != out.pictures[f - 1]) {
                f++;
                continue;
            }
            out.delays[f - 1] += out.delays[f];
            out.pictures.erase(out.pictures.begin() + f);
            out.delays.erase(out.delays.begin() + f);
            targets.erase(targets.begin() + f);
            if (!lines.empty()) lines.erase(lines.begin() + f);
        }
    }

    // Every frame leaves out small things on its own, so a pixel that rests could come and go. Where the original keeps its color for
    // a while, it is now either left out all that time or not at all. True if anything changed.
    bool holdStill(Result& out, std::vector<std::vector<int>> const& targets) {
        int const frames = static_cast<int>(out.pictures.size());
        if (frames < 2) return false;
        std::atomic<bool> any = false;
        parallel(out.height, [&](int y) {
            std::vector<int> time(out.palette.size() + 1);
            for (int i = y * out.width; i < (y + 1) * out.width; i++) {
                // The movie starts over, so a stretch may go on from the last frame to the first.
                int first = 0;
                while (first < frames && targets[first][i] == targets[(first + frames - 1) % frames][i]) first++;
                if (first == frames) first = 0;
                for (int n = 0; n < frames;) {
                    int const color = targets[(first + n) % frames][i], start = n;
                    int all = 0, best = color;
                    bool same = true;
                    for (; n < frames && targets[(first + n) % frames][i] == color; n++) {
                        int const f = (first + n) % frames, shown = out.pictures[f][i];
                        same &= shown == out.pictures[(first + start) % frames][i];
                        time[shown + 1] += out.delays[f], all += out.delays[f];
                    }
                    if (!same) {
                        if (time[color + 1] < all * .05f) {
                            for (int k = start; k < n; k++) {
                                if (int c = out.pictures[(first + k) % frames][i]; time[c + 1] > time[best + 1]) best = c;
                            }
                        }
                        any = true;
                    }
                    for (int k = start; k < n; k++) {
                        int& shown = out.pictures[(first + k) % frames][i];
                        time[shown + 1] = 0;
                        if (!same) shown = best;
                    }
                }
            }
        });
        return any;
    }

    Result attemptMovie(std::vector<Image> const& images, std::vector<int> const& delays, int detail, Options const& options, bool thorough, Meter meter) {
        Result out;
        auto const sized = sizedTo(images, detail);
        auto const& originals = sized.originals;
        if (!quantize(sized, options, out)) return out;
        meter.set(.05);
        out.delays = delays;
        std::vector<Lab> tones;
        for (auto const& c : out.palette) tones.push_back(toLab(c));
        // Even at 0 a little smoothing over time is needed, or the noise of GIF colors moves in every frame.
        auto targets = out.pictures;
        std::vector<std::vector<char>> lines;
        if (options.pixelArt && options.simplify > 0) lines = linesIn(targets, out.width, out.height, tones);
        if (!options.pixelArt || options.simplify > 0) smooth(out.pictures, out.width, out.height, tones, originals, options.simplify * 0.006f, 0.01f + options.simplify * 0.012f, lines);
        if (options.simplify > 0) {
            auto shared = common(out.pictures, 0, static_cast<int>(out.pictures.size()));
            for (size_t f = 0; f < out.pictures.size(); f++) ignoreSmallChanges(out.pictures[f], shared, out.width, out.height, tones, options.simplify * 0.04f, lines.empty() ? std::vector<char>{} : lines[f]);
        }
        joinFrames(out, targets, lines);
        showLive(options, out, out.pictures[0], thorough ? kPaint : 50000);
        meter.set(.1);
        auto stop = [&] {
            if (meter.stopped()) out.error = "Stopped.";
            return meter.stopped();
        };
        if (stop()) return out;
        auto order = orderOf(out, thorough);
        // With every pixel exact, whatever comes back is the very same again.
        auto reuse = options.pixelArt && options.simplify == 0 ? Reuse::Scattered : Reuse::Unknown;
        meter.set(.2);
        // Fewer details also make the rest easier to pack, which reveals more to drop.
        for (int round = 0; options.simplify > 0 && round < (thorough ? 3 : 1); round++) {
            composeOverTime(out, order, false, reuse, thorough ? meter.part(.2 + round * .1, .3 + round * .1) : meter.part(.2, .6));
            if (stop()) return out;
            if (!dropWeakOverTime(out, targets, tones, options.simplify * 0.04f, lines)) break;
            joinFrames(out, targets, lines);
        }
        // Only where the pixels are the original ones. In a smaller picture they are mixed anyway, and this would cost many objects.
        if (options.simplify > 0 && out.width == images[0].width && out.height == images[0].height && holdStill(out, targets)) joinFrames(out, targets, lines);
        composeOverTime(out, order, thorough, reuse, meter.part(thorough ? .5 : .6, 1));
        if (stop()) return out;
        out.pixels = out.pictures[0];
        finish(out, options);
        return out;
    }

    // Many GIFs are cut a little wrong: everything moves at a steady pace, but a frame or two is there twice, so the motion
    // gets stuck once in every loop. Takes out these copies. Anything that also rests elsewhere pauses on purpose.
    void smoothLoop(std::vector<Image>& frames, std::vector<int>& delays) {
        int const count = static_cast<int>(frames.size());
        if (count < 8 || std::any_of(delays.begin(), delays.end(), [&](int d) { return d != delays[0]; })) return;
        for (auto const& image : frames) {
            if (image.rgba.size() != frames[0].rgba.size()) return;
        }
        std::vector<float> change(count);  // to the next frame, the last one goes on with the first
        parallel(count, [&](int f) {
            auto const &a = frames[f].rgba, &b = frames[(f + 1) % count].rgba;
            double sum = 0;
            for (size_t i = 0; i < a.size(); i++) sum += std::abs(a[i] - b[i]);
            change[f] = static_cast<float>(sum / a.size());
        });
        auto sorted = change;
        std::sort(sorted.begin(), sorted.end());
        float const usual = sorted[count / 2];
        std::vector<int> copies;
        for (int f = 0; f < count; f++) {
            if (change[f] < usual * .02f) copies.push_back((f + 1) % count);
            else if (change[f] < usual * .25f) return;
        }
        if (copies.empty() || copies.size() > 2) return;
        if (copies.size() == 2 && (copies[0] + 1) % count != copies[1] && (copies[1] + 1) % count != copies[0]) return;
        // The first frame stays, it is the one to see in the editor.
        for (int& f : copies) {
            if (f == 0) f = count - 1;
        }
        std::sort(copies.rbegin(), copies.rend());
        if (copies.size() == 2 && copies[0] == copies[1]) copies[1]--;
        for (int f : copies) frames.erase(frames.begin() + f), delays.erase(delays.begin() + f);
    }

    // Which frames to show, and for how long, when `most` of them are spread evenly over the length of the movie.
    std::vector<std::pair<int, int>> spread(std::vector<int> const& delays, int most) {
        int total = std::accumulate(delays.begin(), delays.end(), 0);
        std::vector<std::pair<int, int>> out;
        size_t f = 0;
        int end = delays[0];
        for (int n = 0; n < most; n++) {
            int from = static_cast<int>(static_cast<int64_t>(total) * n / most), to = static_cast<int>(static_cast<int64_t>(total) * (n + 1) / most);
            while (end <= from && f + 1 < delays.size()) end += delays[++f];
            if (!out.empty() && out.back().first == static_cast<int>(f)) out.back().second += to - from;
            else out.push_back({static_cast<int>(f), to - from});
        }
        return out;
    }

    // How many frames are enough for pixel art below the best quality. All of them if little moves, and never less than five a second.
    int framesFor(std::vector<Image> const& frames, std::vector<int> const& delays, float quality) {
        constexpr size_t kMuch = 30000;  // changed pixels in one loop
        constexpr int kSlowest = 200;
        int const count = static_cast<int>(frames.size());
        int const every = quality >= 7.5f ? 1 : quality >= 2.5f ? 2 : 3;
        if (count < 6 || every == 1) return count;
        std::atomic<size_t> changed = 0;
        parallel(count, [&](int f) {
            auto const &a = frames[f], &b = frames[(f + 1) % count];
            size_t sum = 0;
            for (size_t i = 0; i < std::min(a.rgba.size(), b.rgba.size()); i += 4) sum += !std::equal(&a.rgba[i], &a.rgba[i] + 4, &b.rgba[i]);
            changed += sum;
        });
        if (changed < kMuch) return count;
        std::vector<int> same(count);  // the first one that looks like it
        for (int f = 0; f < count; f++) {
            while (same[f] < f && frames[same[f]].rgba != frames[f].rgba) same[f]++;
        }
        // Around that number, one that meets the same pictures again when the movie repeats itself needs fewer objects.
        int const total = std::accumulate(delays.begin(), delays.end(), 0);
        int const wanted = std::max((count + every - 1) / every, (total + kSlowest - 1) / kSlowest);
        if (wanted >= count) return count;
        int best = wanted;
        double least = 1e9;
        for (int most = wanted; most <= std::min(count - 1, wanted + std::max(1, wanted / 5)); most++) {
            auto shown = spread(delays, most);
            std::set<int> different;
            int shortest = total, longest = 0;
            for (auto [f, time] : shown) different.insert(same[f]);
            for (size_t n = 0; n < shown.size(); n++) {
                int step = (shown[(n + 1) % shown.size()].first - shown[n].first + count) % count;
                shortest = std::min(shortest, step), longest = std::max(longest, step);
            }
            double cost = static_cast<double>(different.size()) + (longest > shortest ? 2 : 0);  // uneven steps stutter
            if (cost < least) least = cost, best = most;
        }
        return best;
    }

    // Keeps the length of the movie and spreads the frames evenly over it.
    void limitFrames(std::vector<Image>& frames, std::vector<int>& delays, int most) {
        for (size_t f = 1; f < frames.size();) {
            if (frames[f].rgba != frames[f - 1].rgba) {
                f++;
                continue;
            }
            delays[f - 1] += delays[f];
            frames.erase(frames.begin() + f);
            delays.erase(delays.begin() + f);
        }
        if (static_cast<int>(frames.size()) <= most) return;
        std::vector<Image> kept;
        std::vector<int> times;
        for (auto [f, time] : spread(delays, most)) kept.push_back(frames[f]), times.push_back(time);
        frames = std::move(kept);
        delays = std::move(times);
    }

    void cut(std::vector<Image>& frames, Area area) {
        for (auto& image : frames) {
            int x = std::clamp(area.x, 0, image.width - 1), y = std::clamp(area.y, 0, image.height - 1);
            Image part{std::clamp(area.x + area.w - x, 1, image.width - x), std::clamp(area.y + area.h - y, 1, image.height - y), {}};
            for (int n = 0; n < part.height; n++) {
                auto row = image.rgba.begin() + (static_cast<ptrdiff_t>(y + n) * image.width + x) * 4;
                part.rgba.insert(part.rgba.end(), row, row + static_cast<ptrdiff_t>(part.width) * 4);
            }
            image = std::move(part);
        }
    }

    // Cuts away what is transparent in all frames, so no detail is wasted on it.
    void crop(std::vector<Image>& frames) {
        int w = frames[0].width, h = frames[0].height, x1 = w, y1 = h, x2 = -1, y2 = -1;
        for (auto const& image : frames) {
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    if (image.rgba[(static_cast<size_t>(y) * w + x) * 4 + 3] < 128) continue;
                    x1 = std::min(x1, x), x2 = std::max(x2, x), y1 = std::min(y1, y), y2 = std::max(y2, y);
                }
            }
        }
        if (x2 < 0 || (!x1 && !y1 && x2 == w - 1 && y2 == h - 1)) return;
        for (auto& image : frames) {
            Image part{x2 - x1 + 1, y2 - y1 + 1, {}};
            for (int y = y1; y <= y2; y++) {
                auto row = image.rgba.begin() + (static_cast<size_t>(y) * w + x1) * 4;
                part.rgba.insert(part.rgba.end(), row, row + part.width * 4);
            }
            image = std::move(part);
        }
    }

    // Cutting something out by hand or by program leaves specks of nothing inside. Those get the color around them.
    void fillSpecks(Image& image) {
        int const w = image.width, h = image.height;
        size_t const most = std::max(3, std::max(w, h) / 45);
        auto clear = [&](int i) { return image.rgba[i * 4ull + 3] < 128; };
        std::vector<char> seen(static_cast<size_t>(w) * h);
        std::vector<int> speck;
        for (int start = 0; start < w * h; start++) {
            if (seen[start] || !clear(start)) continue;
            speck = {start}, seen[start] = 1;
            bool edge = false;
            int sum[3] = {}, count = 0;
            for (size_t n = 0; n < speck.size(); n++) {
                int const x = speck[n] % w, y = speck[n] / w;
                for (int k = 0; k < 8; k++) {
                    int const nx = x + (k < 3 ? -1 : k < 5 ? 0 : 1), ny = y + (k < 3 ? k - 1 : k < 5 ? (k - 3) * 2 - 1 : k - 6);
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) { edge = true; continue; }
                    int const i = ny * w + nx;
                    if (!clear(i)) for (int q = 0; q < 3; q++) sum[q] += image.rgba[i * 4ull + q], count += q == 0;
                    else if (!seen[i]) seen[i] = 1, speck.push_back(i);
                }
            }
            if (edge || speck.size() > most || !count) continue;
            for (int i : speck) {
                for (int q = 0; q < 3; q++) image.rgba[i * 4ull + q] = static_cast<uint8_t>(sum[q] / count);
                image.rgba[i * 4ull + 3] = 255;
            }
        }
    }

    void nowDoing(Options const& options, char const* step) {
        if (options.live) options.live->step = step;
    }

    // Goes from rectangles to shapes, looking at the original in a size that shows a bit more than the rectangles do.
    void useShapes(Result& result, std::vector<Image> const& images, std::vector<int> const& delays, int aim, double work, Live* live, Meter meter) {
        int const own = std::max(images[0].width, images[0].height), now = std::max(result.width, result.height);
        size_t const frames = result.pictures.size();
        int size = std::min(own, frames > 1 ? std::clamp(now * 2, 96, 320) : std::clamp(now * 3 / 2, 200, now > 360 ? 800 : 540));
        // Every place in every frame takes memory and time.
        double const kMostPlaces = frames > 1 ? 4e6 : 1.8e6;
        if (double places = static_cast<double>(size) * size * std::min(images[0].width, images[0].height) / own * frames; places > kMostPlaces) size = static_cast<int>(size * std::sqrt(kMostPlaces / places));
        if (size < 48) return;
        // Which frame of the original each picture stands for.
        std::vector<Image> originals, finer;
        int time = 0, start = 0;
        size_t f = 0;
        std::vector<size_t> from;
        for (size_t n = 0; n < frames; n++) {
            while (f + 1 < images.size() && start + delays[f] <= time) start += delays[f++];
            originals.push_back(shrink(images[f], size)), from.push_back(f);
            if (n < result.delays.size()) time += result.delays[n];
        }
        for (auto const& image : originals) {
            if (image.width != originals[0].width || image.height != originals[0].height) return;
        }
        double const larger = std::min(2., std::sqrt(kMostPlaces * 1.45 / (static_cast<double>(originals[0].width) * originals[0].height * frames)));
        if (larger > 1.2) {
            int const w = static_cast<int>(originals[0].width * larger), h = static_cast<int>(originals[0].height * larger);
            for (size_t n = 0; n < frames; n++) finer.push_back(resample(images[from[n]], w, h));
        }
        fitShapes(result, originals, finer, aim, work, [&](double share) { meter.set(share); }, [&] { return meter.stopped(); }, live);
    }

    Image enlargedBack(Image const& image, int scale) {
        Image native{image.width / scale, image.height / scale, {}};
        for (int y = 0; y < native.height; y++) {
            for (int x = 0; x < native.width; x++) {
                auto p = &image.rgba[(static_cast<size_t>(y) * scale * image.width + x * scale) * 4];
                native.rgba.insert(native.rgba.end(), p, p + 4);
            }
        }
        return native;
    }
}

Hsv closestTone(Color color) { return toHsv(color); }
Color colorOf(Hsv tone) { return fromHsv(tone); }

Image shrink(Image const& image, int longest) {
    double ratio = static_cast<double>(longest) / std::max(image.width, image.height);
    if (ratio >= 1) return image;
    return resample(image, std::max(1, static_cast<int>(image.width * ratio)), std::max(1, static_cast<int>(image.height * ratio)));
}

Result convert(Animation const& source, Options const& wanted, std::atomic<float>* progress) {
    Crew crew;
    Meter bar{progress};
    bar.set(0);
    Result failed;
    if (source.frames.empty() || source.frames[0].empty()) {
        failed.error = "The image is empty.";
        return failed;
    }
    auto options = wanted;
    nowDoing(options, "Preparing the picture");
    options.detail = std::clamp(options.detail, 4, source.frames.size() > 1 ? kMostMoviePixels : kMostPixels);
    options.colors = std::clamp(options.colors, 1, kMostColors);
    if (options.maxObjects < 1) options.maxObjects = std::numeric_limits<int>::max();
    if (options.maxFrames < 1) options.maxFrames = std::numeric_limits<int>::max();

    std::vector<Image> images;
    float pixelSize = 0;
    if (options.pixelArt) {
        // The part alone tells best. If there is too little in it, the whole picture helps.
        auto grid = findGrid(source, options.part, options.pixelSize);
        if (grid.size <= 0 && !options.part.empty()) grid = findGrid(source);
        // Whoever turns this on for a small picture without a visible grid most likely has art where every pixel is one.
        if (auto const& size = source.frames[0]; grid.size <= 0 && options.pixelSize <= 0 && std::max(size.width, size.height) <= 256) grid.size = 1;
        if (grid.size <= 0) {
            failed.error = "No pixel grid found. Set the pixel size in Advanced.";
            return failed;
        }
        auto const area = options.part.empty() ? Area{0, 0, source.frames[0].width, source.frames[0].height} : options.part;
        if (std::max(area.w, area.h) / grid.size > (source.frames.size() > 1 ? kMostMovieArt : kMostPixels)) {
            failed.error = "Too many pixels. Select a smaller part.";
            return failed;
        }
        images = readCells(source, options.part, grid);
        pixelSize = grid.size;
        float const lower = 10 - std::clamp(options.quality, 0.f, 10.f);
        options.simplify = static_cast<int>(std::ceil(lower * 1.2f - .01f));
        options.detail = kMostPixels, options.colors = kMostColors, options.autoLevel = kManual, options.slopes = false;
    }
    else {
        images = source.frames;
        if (!options.part.empty()) cut(images, options.part);
    }
    auto delays = source.delays;
    delays.resize(images.size(), 100);
    smoothLoop(images, delays);
    limitFrames(images, delays, options.maxFrames);
    int scale = 0;
    for (auto const& image : images) scale = options.pixelArt ? 1 : std::gcd(scale, pixelArtScale(image));
    if (scale > 1) {
        for (auto& image : images) image = enlargedBack(image, scale);
    }
    if (options.pixelArt) {
        if (options.removeBackground) clearCells(images, source, options.clearGaps);
        if (options.quality < 10) joinColors(images, (10 - std::max(options.quality, 0.f)) * .011f);
    }
    else if (options.removeBackground) cutFrames(images), removeBackground(images, options.clearGaps, scale <= 1);
    crop(images);
    bool everything = options.autoLevel > 10.5f;
    // Decisions are made on the busiest of a few frames. The first one may be empty or fading in.
    int busiest = 0;
    size_t most = 0;
    for (size_t n = 0; n < std::min<size_t>(images.size(), 6); n++) {
        auto f = n * images.size() / std::min<size_t>(images.size(), 6);
        auto const& p = images[f].rgba;
        size_t edges = 0;
        for (size_t i = 4; i < p.size(); i += 4) edges += p[i + 3] >= 128 && std::abs(p[i] - p[i - 4]) + std::abs(p[i + 1] - p[i - 3]) + std::abs(p[i + 2] - p[i - 2]) > 48;
        if (edges > most) most = edges, busiest = static_cast<int>(f);
    }
    // The high levels are for clarity: more pixels are allowed, small text counts, and all edges stay exact.
    bool still = images.size() == 1, sharp = still && options.autoLevel > 6.5f;
    if (still && options.autoLevel >= 8) options.slopes = false;
    // Shapes at any angle can only come close, never be exact. So the high levels and enlarged pixel art do without them.
    bool const shapes = options.shapes && !options.pixelArt && !everything && options.autoLevel < 8 && scale <= 1 && std::max(images[0].width, images[0].height) > 64;
    // Where nearly everything moves all the time, as in a video of a game, exact pixels only fit if there are very few of them, and
    // even the highest level looks blocky. Free shapes show far more with as many objects. Whether it is like that only turns out later.
    int const ownSize = std::max(images[0].width, images[0].height);
    bool const maybeHeavy = options.shapes && !options.pixelArt && !still && options.autoLevel >= 8 && scale <= 1 && ownSize > 160;
    bool fill = false;  // use up what the game can take
    bool const maybeEither = options.shapes && !options.pixelArt && options.autoLevel >= 8 && !everything && scale <= 1 && ownSize > 64;
    if (maybeHeavy || maybeEither) {
        bar.to = still ? .35f : .5f;
        if (options.live) options.live->until = bar.to;
    }
    if (maybeHeavy && everything) {
        // If not even this size fits with every pixel, there is no use in trying larger ones, which takes minutes.
        auto probe = options;
        probe.colors = kMostColors, probe.simplify = 4, probe.slopes = false;
        auto quick = attemptMovie(images, delays, 160, probe, false, bar.part(0, .15));
        if (quick.error.empty() && static_cast<int>(quick.rects.size()) + quick.triggers > std::min(options.maxObjects, kMostObjects)) {
            everything = false, fill = true, options.autoLevel = 10;
            options.maxObjects = std::min(options.maxObjects, kMostObjects);
        }
        if (bar.stopped()) {
            failed.error = "Stopped.";
            return failed;
        }
    }
    if (shapes) {
        bar.to = .5f;
        for (auto& image : images) fillSpecks(image);
        if (options.live) options.live->until = .5f;
    }
    Prepared prepared(std::span(&images[busiest], 1));  // for a still, this is all there is
    Reference reference(images[busiest], sharp ? kMostPixels : 400);
    reference.movie = !still;
    // A staircase is what pixel art should look like. In animations, objects that stay are worth more than slopes.
    options.slopes = options.slopes && images.size() == 1 && scale <= 1 && std::max(images[0].width, images[0].height) > 64;
    // Every object has its own hue, saturation and brightness, so more colors only cost the extra objects.
    auto enoughColors = [&](int least) {
        float level = options.autoLevel;
        int cap = still ? level >= 8 ? 128 : level > 6.5f ? 96 : 32 : level >= 8 ? 96 : level > 6.5f ? 64 : 32;
        return colorsNeeded(images, least, cap, level >= 8 ? .02f : level > 6.5f ? .03f : .055f);
    };
    if (everything) {
        // Nothing to choose: all pixels, all colors, and only what nobody could see is left out.
        options.detail = still ? kMostPixels : kMostMovieArt, options.colors = kMostColors, options.simplify = kLeastSimplify, options.slopes = false;
        options.maxObjects = std::min(options.maxObjects, kMostObjects);
    }
    else if (options.autoLevel > kManual) {
        nowDoing(options, "Choosing size and colors");
        if (sharp) options.colors = enoughColors(16);
        auto single = options;
        single.maxObjects = std::max(20, static_cast<int>(options.maxObjects / (1 + 0.15 * (images.size() - 1))));
        choose(images[busiest], prepared, single, reference, std::sqrt(static_cast<double>(images.size())), images.size() > 1 ? bar.part(fill ? .15 : .04, .3) : bar.part(.02, options.slopes ? .55 : .9));
        options.aim = single.aim, options.detail = single.detail, options.colors = single.colors, options.simplify = single.simplify;
        if (bar.stopped()) {
            failed.error = "Stopped.";
            return failed;
        }
    }

    if (!sharp && !everything && options.autoLevel >= 4 && !(still && shapes && options.slopes)) options.colors = enoughColors(options.colors);

    // How often it takes to meet a limit is not known before, so every try then gets a part of what is left of the bar.
    Meter stage;
    auto next = [&](double share) {
        float now = progress ? progress->load() : 0;
        stage = {progress, now, now + std::max(0.f, bar.to - now) * static_cast<float>(share)};
    };
    auto make = [&](int detail, bool thorough) {
        nowDoing(options, thorough ? still ? "Building the picture" : "Building the frames" : "Trying out sizes");
        return images.size() > 1 ? attemptMovie(images, delays, detail, options, thorough, stage) : attempt(prepared, detail, options, thorough, stage);
    };
    bool const limited = options.maxObjects < std::numeric_limits<int>::max();
    auto needs = [&](Result const& r) {
        int const count = static_cast<int>(r.shapes.empty() ? r.rects.size() : r.shapes.size()) + r.triggers;
        return limited && options.placed && r.error.empty() ? std::max(count, options.placed(r)) : count;
    };
    auto fits = [&](Result const& r, double slack) { return needs(r) <= options.maxObjects * slack; };
    int full = std::min(options.detail, std::max(images[0].width, images[0].height)), detail = full;
    // Fewer frames are only worth it if the whole animation turns out heavy.
    if (options.pixelArt && wanted.maxFrames < 1 && !still) {
        constexpr size_t kHeavy = 10000;
        if (int enough = framesFor(images, delays, options.quality); enough < static_cast<int>(images.size())) {
            next(.35);
            auto all = make(detail, false);
            if (all.error.empty() && all.rects.size() + all.triggers > kHeavy) limitFrames(images, delays, enough);
        }
    }
    // Pixel art without a limit has only one possible size, so there is nothing to try first.
    bool settled = images.size() == 1 || (options.pixelArt && options.maxObjects == std::numeric_limits<int>::max());
    // Made only a little smaller, thin lines and edges become ragged. So at the high levels a movie keeps its size if that is close.
    if (int const own = std::max(images[0].width, images[0].height); !still && options.autoLevel >= 8 && own <= kMostKeptMovie && detail * 5 >= own * 4) detail = full = own;
    if (everything) settled = true;  // the size is given, and trying it out first would double the time
    if (everything && still) {
        // A large photo can be too much for the game. Quick tries tell how much has to go, the thorough one is only done once.
        // First a bit more of what hardly shows, and only then the size.
        for (int tries = 0; tries < 8 && !bar.stopped(); tries++) {
            next(.12);
            auto quick = make(detail, false);
            if (!quick.error.empty() || fits(quick, 1.03)) break;
            if (options.simplify < 4) options.simplify++;
            else detail = std::max(1, static_cast<int>(detail * std::min(.95, std::sqrt(options.maxObjects / static_cast<double>(needs(quick))))));
        }
    }
    next(!settled || options.maxObjects < std::numeric_limits<int>::max() ? .3 : 1);
    auto result = make(detail, settled && (still || !everything));
    // The size was chosen by looking at one frame. If the whole movie turns out far more expensive, a smaller one is the better deal.
    double const fair = 1000 * std::pow(1.6, std::clamp(options.autoLevel, -3.f, 10.f) - 1);
    while (!still && !everything && options.autoLevel > kManual && result.error.empty() && detail > 80 && result.rects.size() > fair) {
        detail = full = std::max(80, static_cast<int>(detail * std::clamp(std::sqrt(fair / result.rects.size()), .6, .9)));
        next(.3);
        result = make(detail, false);
    }
    for (int tries = 0; fill && result.error.empty() && tries < 3; tries++) {
        // In a movie like that, the proper way needs about a third less than a quick try.
        double const room = options.maxObjects * 1.3 / needs(result);
        if (room > .94 && room < 1.12) break;
        int const wider = std::clamp(static_cast<int>(detail * std::pow(room, .6)), 40, std::min(ownSize, kMostMoviePixels));
        if (wider == detail) break;
        detail = full = wider;
        next(.3);
        result = make(detail, false);
    }
    if (result.error.empty() && fits(result, fill ? 1.5 : 1.06) && !settled) next(1), result = make(detail, true);
    // Up there every pixel stays, so rather leave out a bit more of what hardly shows.
    while (everything && !still && result.error.empty() && !fits(result, 1) && options.simplify < 4) options.simplify++, next(.5), result = make(detail, false);
    while (result.error.empty() && !fits(result, 1)) {
        // Find the most detail that fits with quick tries, then do that one properly.
        // Quick tries need a few percent more objects than the proper one.
        int low = 1, high = full;
        detail = std::clamp(static_cast<int>(full * std::sqrt(static_cast<double>(options.maxObjects) / needs(result))), 1, std::max(1, full - 1));
        for (int tries = 0; tries < (images.size() > 1 ? 5 : 7) && high - low > std::max(1, high / 30); tries++) {
            next(.15);
            (fits(make(detail, false), 1.06) ? low : high) = detail;
            detail = (low + high) / 2;
        }
        detail = low;
        // A blurry smudge at full speed is worse than a clear picture with fewer frames.
        if (images.size() > 8 && detail < std::min(full, 40)) {
            limitFrames(images, delays, std::max(8, static_cast<int>(images.size() * 2 / 3)));
            next(.15);
            result = make(full, false);
            detail = full;
            if (fits(result, 1)) next(.9), result = make(full, true);
            continue;
        }
        next(.7);
        result = make(detail, true);
        while (result.error.empty() && !fits(result, 1) && detail > 1) {
            detail = std::max(1, std::min(detail - 1, static_cast<int>(detail * 0.98)));
            next(.5);
            result = make(detail, true);
        }
        break;
    }
    int const shownSize = std::max(result.width, result.height);
    bool const heavy = maybeHeavy && !everything && shownSize <= 160 && shownSize * 5 < ownSize * 3;
    // The same for all others at the high levels. Exact pixels are best for flat drawings, but photos and paintings have no flat areas, and
    // with as many shapes they come closer. Which one it is shows once both are there.
    auto off = [&](Result const& r) {
        double sum = 0;
        int const samples = still ? 1 : 5;
        for (int n = 0; n < samples; n++) {
            size_t const f = r.pictures.size() * n / samples;
            int time = std::accumulate(r.delays.begin(), r.delays.begin() + (still ? 0 : f), 0);
            size_t from = 0;
            for (; from + 1 < images.size() && time >= delays[from]; from++) time -= delays[from];
            sum += offFrom(r, images[from], f) / samples;
        }
        return static_cast<float>(sum);
    };
    bool const either = !heavy && maybeEither && result.error.empty() && off(result) > .014f;
    auto const exact = either ? result : Result{};
    if ((shapes || heavy || either) && result.error.empty()) {
        // More objects take more work until they are where they belong.
        double const work = still ? 2e8 * std::clamp(result.rects.size() / 600., 1., 3.) : 6e8 * std::clamp(result.rects.size() / 8000., 1., 3.);
        auto const rest = Meter{progress, bar.to, 1};
        rest.set(0);
        // Shapes are cut into other pieces than rectangles, so it takes another look at the limit.
        auto const before = limited ? result : Result{};
        int aim = options.aim;
        for (int tries = 0;; tries++) {
            useShapes(result, images, delays, aim, work, options.live.get(), rest);
            int const over = needs(result) - options.maxObjects, have = static_cast<int>(result.shapes.size());
            if (!limited || over <= 0 || !have || rest.stopped()) break;
            // The rectangles do fit.
            bool const last = tries == 2 || have <= over;
            result = before;
            if (last) break;
            aim = std::max(1, have - over - over / 4);
        }
        if (rest.stopped()) {
            failed.error = "Stopped.";
            return failed;
        }
        if (either && off(result) > off(exact) * .97f) result = exact;
    }
    bar.to = 1;
    bar.set(1);
    result.reduced = detail < full;
    result.pixelSize = pixelSize;
    if (result.error.empty()) {
        result.difference = 0;
        int total = std::max(1, std::accumulate(delays.begin(), delays.end(), 0)), samples = images.size() > 1 ? 6 : 1;
        auto at = [](std::vector<int> const& times, int time) {
            size_t f = 0;
            for (; f + 1 < times.size() && time >= times[f]; f++) time -= times[f];
            return f;
        };
        for (int n = 0; n < samples; n++) {
            int time = static_cast<int>((n + 0.5) * total / samples);
            result.difference += Reference(images[at(delays, time)], sharp ? kMostPixels : 400).error(result, result.pictures[at(result.delays, time)]) / samples;
        }
        // A tenth of a block for each pixel, within reason.
        result.blocks = std::clamp(static_cast<int>(std::lround(result.detail / 10.0)), 3, 30);
    }
    return result;
}

bool gapsInside(Animation const& source) {
    if (source.frames.size() != 1) return true;
    // Logos are a few flat colors. Drawings and photos have shades.
    auto const& p = source.frames[0].rgba;
    std::map<int, size_t> bins;
    size_t all = 0;
    for (size_t i = 0; i < p.size(); i += 4 * 7) {
        if (p[i + 3] >= 128) bins[(p[i] >> 3) << 10 | (p[i + 1] >> 3) << 5 | p[i + 2] >> 3]++, all++;
    }
    std::vector<size_t> counts;
    for (auto const& [key, n] : bins) counts.push_back(n);
    std::sort(counts.rbegin(), counts.rend());
    size_t flat = 0;
    for (size_t n = 0; n < std::min<size_t>(6, counts.size()); n++) flat += counts[n];
    return flat < all * .85;
}

bool flatBackground(Animation const& source) {
    size_t frames = source.frames.size(), samples = std::min<size_t>(frames, 5);
    std::vector<Lab> border;
    size_t clear = 0;
    for (size_t n = 0; n < samples; n++) {
        auto const& image = source.frames[n * frames / samples];
        auto add = [&](int x, int y) {
            auto p = &image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
            if (p[3] < 128) clear++;
            else border.push_back(toLab({p[0], p[1], p[2]}));
        };
        for (int x = 0; x < image.width; x++) add(x, 0), add(x, image.height - 1);
        for (int y = 0; y < image.height; y++) add(0, y), add(image.width - 1, y);
    }
    if (border.size() < clear * 4 || border.empty()) return false;  // transparent already
    // The color most of the border is close to, looked for among a few of its pixels.
    size_t best = 0;
    Lab plain;
    for (size_t n = 0; n < 24; n++) {
        auto const& color = border[n * border.size() / 24];
        size_t count = std::count_if(border.begin(), border.end(), [&](Lab const& other) { return distance(color, other) < kBackground * kBackground; });
        if (count > best) best = count, plain = color;
    }
    if (best < border.size() * 0.8) return false;
    // Something has to be left in the end.
    size_t other = 0, all = 0;
    for (size_t n = 0; n < samples; n++) {
        auto const& p = source.frames[n * frames / samples].rgba;
        for (size_t i = 0; i < p.size(); i += 4, all++) other += p[i + 3] >= 128 && distance(toLab({p[i], p[i + 1], p[i + 2]}), plain) > kFringe * kFringe;
    }
    return other * 200 > all;
}

std::vector<int> draw(Result const& result, int frame) {
    std::vector<int> out(static_cast<size_t>(result.width) * result.height, -1);
    auto rects = result.rects;
    std::stable_sort(rects.begin(), rects.end(), [](Rect const& a, Rect const& b) { return a.layer < b.layer; });
    for (auto const& r : rects) {
        if (!result.sets.empty() && !result.sets[r.set][frame]) continue;
        eachPixel(r, [&](int x, int y) { out[static_cast<size_t>(y) * result.width + x] = r.color; });
    }
    return out;
}
}
