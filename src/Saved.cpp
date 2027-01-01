#include "Saved.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <type_traits>

namespace pix {
namespace {
    constexpr char kMark[8] = {'g', 'd', 'a', 'r', 't', 0, 0, 1};  // the last one is the version
    constexpr char const* kEnding = ".gdart";
    constexpr size_t kMostName = 200;
    constexpr size_t kFront = 64 + kMostName + kSavedPicture * kSavedPicture * 4;  // all that comes before the result fits in this
    constexpr int kMostSide = 8192, kMostFrames = 4096;

    uint64_t hashOf(char const* data, size_t size) {
        uint64_t out = 14695981039346656037ull;
        for (size_t n = 0; n < size; n++) out = (out ^ static_cast<uint8_t>(data[n])) * 1099511628211ull;
        return out;
    }

    struct Writer {
        std::string out;
        template <class T>
        void put(T value) {
            static_assert(std::is_arithmetic_v<T>);
            out.append(reinterpret_cast<char const*>(&value), sizeof(T));
        }
        void count(size_t n) { put(static_cast<uint32_t>(n)); }
        void bits(std::vector<char> const& flags) {
            count(flags.size());
            for (size_t n = 0; n < flags.size(); n += 8) {
                uint8_t byte = 0;
                for (size_t b = 0; b < 8 && n + b < flags.size(); b++) byte |= (flags[n + b] ? 1 : 0) << b;
                put(byte);
            }
        }
    };

    // Once something does not fit, `fine` is off and only zeros come out.
    struct Reader {
        std::string const& data;
        size_t at = 0;
        bool fine = true;

        template <class T>
        T get() {
            T value{};
            if (!fine || data.size() - at < sizeof(T)) return fine = false, value;
            std::memcpy(&value, data.data() + at, sizeof(T));
            at += sizeof(T);
            if constexpr (std::is_floating_point_v<T>) {
                if (!std::isfinite(value)) return fine = false, T{};
            }
            return value;
        }
        // How many of something follow, each of them at least `size` bytes long. So a damaged number never asks for too much memory.
        size_t count(size_t size) {
            size_t const n = get<uint32_t>();
            if (n > (data.size() - at) / size) fine = false;
            return fine ? n : 0;
        }
        std::vector<char> bits() {
            size_t const n = get<uint32_t>();
            if (!fine || (n + 7) / 8 > data.size() - at) return fine = false, std::vector<char>{};
            std::vector<char> out(n);
            for (size_t k = 0; k < n; k++) out[k] = data[at + k / 8] >> (k % 8) & 1;
            at += (n + 7) / 8;
            return out;
        }
        void need(bool right) { fine = fine && right; }
    };

    void writeResult(Writer& w, Result const& r) {
        w.put(r.width), w.put(r.height), w.put(r.triggers);
        w.count(r.tones.size());
        for (auto const& t : r.tones) w.put(t.h), w.put(t.s), w.put(t.v);
        w.count(r.delays.size());
        for (int d : r.delays) w.put(d);
        w.count(r.sets.size());
        for (auto const& s : r.sets) w.bits(s);
        w.count(r.hiders.size());
        for (auto const& h : r.hiders) w.bits(h);
        w.count(r.hidersOf.size());
        for (auto const& list : r.hidersOf) {
            w.count(list.size());
            for (int h : list) w.put(h);
        }
        // Only one of them is placed.
        w.count(r.shapes.empty() ? r.rects.size() : 0);
        if (r.shapes.empty()) for (auto const& q : r.rects) {
            w.put(q.x), w.put(q.y), w.put(q.w), w.put(q.h), w.put(q.color), w.put(q.layer), w.put(q.set);
            w.put(static_cast<uint8_t>(q.turned));
            if (q.turned) for (float g : q.grow) w.put(g);
        }
        w.count(r.shapes.size());
        for (auto const& s : r.shapes) {
            w.put(static_cast<uint8_t>(s.kind));
            w.put(s.x), w.put(s.y), w.put(s.w), w.put(s.h), w.put(s.turn);
            w.put(s.tone.h), w.put(s.tone.s), w.put(s.tone.v), w.put(s.layer), w.put(s.set);
        }
    }

    // Checks everything that placing relies on.
    Result readResult(Reader& in) {
        Result r;
        r.width = in.get<int>(), r.height = in.get<int>(), r.triggers = in.get<int>();
        in.need(r.width > 0 && r.height > 0 && r.width <= kMostSide && r.height <= kMostSide && r.triggers >= 0);
        auto tone = [&] {
            Hsv t;
            t.h = in.get<int>(), t.s = in.get<int>(), t.v = in.get<int>();
            return t;
        };
        r.tones.resize(in.count(12));
        for (auto& t : r.tones) t = tone();
        r.delays.resize(in.count(4));
        for (int& d : r.delays) d = in.get<int>(), in.need(d >= 0 && d < 10'000'000);
        size_t const frames = r.delays.size();
        in.need(frames <= kMostFrames);
        bool const moves = frames > 1;
        r.sets.resize(in.count(4));
        for (auto& s : r.sets) s = in.bits(), in.need(!moves || s.size() == frames);
        r.hiders.resize(in.count(4));
        for (auto& h : r.hiders) h = in.bits(), in.need(!moves || h.size() == frames);
        r.hidersOf.resize(in.count(4));
        for (auto& list : r.hidersOf) {
            list.resize(in.count(4));
            for (int& h : list) h = in.get<int>(), in.need(h >= 0 && h < static_cast<int>(r.hiders.size()));
        }
        in.need(!moves || r.sets.size() == r.hidersOf.size());
        auto set = [&] {
            int const n = in.get<int>();
            in.need(n >= 0 && (!moves || !n || n < static_cast<int>(r.sets.size())));
            return n;
        };
        constexpr int kFar = kMostSide * 4;
        r.rects.resize(in.count(29));
        for (auto& q : r.rects) {
            q.x = in.get<int>(), q.y = in.get<int>(), q.w = in.get<int>(), q.h = in.get<int>(), q.color = in.get<int>(), q.layer = in.get<int>(), q.set = set();
            q.turned = in.get<uint8_t>();
            in.need(std::abs(static_cast<long long>(q.x)) <= kFar && std::abs(static_cast<long long>(q.y)) <= kFar && q.w > 0 && q.h > 0 && q.w <= kFar && q.h <= kFar);
            in.need(q.color >= 0 && q.color < static_cast<int>(r.tones.size()));
            if (q.turned) for (float& g : q.grow) g = in.get<float>(), in.need(std::abs(g) <= 16);
        }
        r.shapes.resize(in.count(41));
        for (auto& s : r.shapes) {
            s.kind = in.get<uint8_t>();
            s.x = in.get<float>(), s.y = in.get<float>(), s.w = in.get<float>(), s.h = in.get<float>(), s.turn = in.get<float>();
            s.tone = tone();
            s.layer = in.get<int>(), s.set = set();
            in.need(s.kind <= Shape::Inner && std::abs(s.x) <= kFar && std::abs(s.y) <= kFar && s.w >= 0 && s.h >= 0 && s.w <= kFar && s.h <= kFar);
        }
        in.need(!r.rects.empty() || !r.shapes.empty());
        return r;
    }
}

Image smallPicture(Result const& r) {
    Image out;
    if (!r.shown.empty()) {
        out = {r.shownWidth, r.shownHeight, r.shown[r.shown.size() / 2]};
    }
    else if (!r.pictures.empty()) {
        auto const& pixels = r.pictures[r.pictures.size() / 2];
        out = {r.width, r.height, std::vector<uint8_t>(pixels.size() * 4)};
        for (size_t n = 0; n < pixels.size(); n++) {
            if (pixels[n] < 0) continue;
            auto const& c = r.palette[pixels[n]];
            out.rgba[n * 4] = c.r, out.rgba[n * 4 + 1] = c.g, out.rgba[n * 4 + 2] = c.b, out.rgba[n * 4 + 3] = 255;
        }
    }
    return out.empty() ? out : shrink(out, kSavedPicture);
}

std::string save(std::filesystem::path const& folder, Saved const& import) {
    Writer w;
    w.out.append(kMark, sizeof(kMark));
    auto name = import.name.substr(0, kMostName);
    // Not in the middle of a letter.
    if (name.size() < import.name.size()) {
        while (!name.empty() && (static_cast<uint8_t>(import.name[name.size()]) & 0xC0) == 0x80) name.pop_back();
    }
    w.count(name.size()), w.out += name;
    w.put(import.objects), w.put(import.frames), w.put(import.length);
    auto const& p = import.picture;
    w.put(p.width), w.put(p.height);
    w.out.append(reinterpret_cast<char const*>(p.rgba.data()), p.rgba.size());
    size_t const from = w.out.size();
    w.put(import.blocks), w.put(static_cast<uint8_t>(import.spread));
    writeResult(w, import.result);
    uint64_t const same = hashOf(w.out.data() + from, w.out.size() - from);
    w.put(hashOf(w.out.data(), w.out.size()));

    std::error_code error;
    std::filesystem::create_directories(folder, error);
    char title[17];
    std::snprintf(title, sizeof(title), "%016llx", static_cast<unsigned long long>(same));
    auto const file = folder / (std::string(title) + kEnding), part = folder / (std::string(title) + ".part");
    // Under another name until it is complete, so there is never half a file in the gallery.
    {
        std::ofstream out(part, std::ios::binary);
        out.write(w.out.data(), static_cast<std::streamsize>(w.out.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(part, error);
            return "The import could not be saved to the gallery.";
        }
    }
    std::filesystem::rename(part, file, error);
    if (error) {
        std::error_code ignored;
        std::filesystem::remove(part, ignored);
        return "The import could not be saved to the gallery.";
    }
    return {};
}

std::optional<Saved> openSaved(std::filesystem::path const& file, bool whole) {
    std::error_code error;
    auto const size = std::filesystem::file_size(file, error);
    if (error || size < sizeof(kMark) + 8 || size > (1ull << 30)) return {};
    std::string data(whole ? static_cast<size_t>(size) : std::min(static_cast<size_t>(size), kFront), 0);
    std::ifstream in(file, std::ios::binary);
    if (!in.read(data.data(), static_cast<std::streamsize>(data.size()))) return {};
    if (std::memcmp(data.data(), kMark, sizeof(kMark))) return {};
    if (whole) {
        uint64_t sum;
        std::memcpy(&sum, data.data() + data.size() - 8, 8);
        data.resize(data.size() - 8);
        if (sum != hashOf(data.data(), data.size())) return {};
    }

    Saved out;
    Reader r{data, sizeof(kMark)};
    size_t const letters = r.count(1);
    if (!r.fine || letters > kMostName) return {};
    out.name = data.substr(r.at, letters), r.at += letters;
    out.objects = r.get<int>(), out.frames = r.get<int>(), out.length = r.get<int>();
    auto& p = out.picture;
    p.width = r.get<int>(), p.height = r.get<int>();
    r.need(p.width >= 0 && p.height >= 0 && p.width <= kSavedPicture && p.height <= kSavedPicture);
    size_t const bytes = r.fine ? static_cast<size_t>(p.width) * p.height * 4 : 0;
    r.need(bytes <= data.size() - r.at);
    if (!r.fine) return {};
    p.rgba.assign(data.begin() + r.at, data.begin() + r.at + bytes), r.at += bytes;
    if (!whole) return out;
    out.blocks = r.get<float>(), out.spread = r.get<uint8_t>();
    r.need(out.blocks >= .5f && out.blocks <= 100);
    out.result = readResult(r);
    if (!r.fine || r.at != data.size()) return {};
    return out;
}

std::vector<std::filesystem::path> listSaved(std::filesystem::path const& folder) {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() != kEnding) continue;
        std::error_code unknown;
        auto const time = it->last_write_time(unknown);
        found.push_back({unknown ? std::filesystem::file_time_type::min() : time, it->path()});
    }
    std::sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a > b; });
    std::vector<std::filesystem::path> out;
    for (auto& one : found) out.push_back(std::move(one.second));
    return out;
}
}
