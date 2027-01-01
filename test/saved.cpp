// savedtest <empty folder> <image>...
// Saves imports the way the gallery does, reads them back and compares. Then damages the files, which must never crash or be taken for good ones.
#include "../src/Saved.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numeric>
#include <random>
#include <thread>

namespace fs = std::filesystem;

static int wrong = 0;
static void check(bool fine, char const* what) {
    if (!fine) wrong++;
    std::printf("  %s %s\n", fine ? "ok   " : "WRONG", what);
}

static std::string bytesOf(fs::path const& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

static bool sameTone(pix::Hsv a, pix::Hsv b) { return a.h == b.h && a.s == b.s && a.v == b.v; }

// All that placing uses.
static bool same(pix::Result const& a, pix::Result const& b) {
    if (a.width != b.width || a.height != b.height || a.triggers != b.triggers || a.delays != b.delays) return false;
    if (a.sets != b.sets || a.hiders != b.hiders || a.hidersOf != b.hidersOf || a.tones.size() != b.tones.size()) return false;
    for (size_t n = 0; n < a.tones.size(); n++) if (!sameTone(a.tones[n], b.tones[n])) return false;
    if (a.shapes.size() != b.shapes.size()) return false;
    for (size_t n = 0; n < a.shapes.size(); n++) {
        auto const &p = a.shapes[n], &q = b.shapes[n];
        if (p.kind != q.kind || p.x != q.x || p.y != q.y || p.w != q.w || p.h != q.h || p.turn != q.turn || !sameTone(p.tone, q.tone) || p.layer != q.layer || p.set != q.set) return false;
    }
    if (!a.shapes.empty()) return true;
    if (a.rects.size() != b.rects.size()) return false;
    for (size_t n = 0; n < a.rects.size(); n++) {
        auto const &p = a.rects[n], &q = b.rects[n];
        if (p.x != q.x || p.y != q.y || p.w != q.w || p.h != q.h || p.color != q.color || p.layer != q.layer || p.set != q.set || p.turned != q.turned) return false;
        if (p.turned && !std::equal(p.grow, p.grow + 4, q.grow)) return false;
    }
    return true;
}

int main(int count, char** args) {
    fs::path const folder = args[1];
    if (count < 3 || !pix::listSaved(folder).empty()) return std::printf("needs an empty folder and images\n"), 1;
    std::mt19937 random(1);
    std::vector<fs::path> made;
    for (int n = 2; n < count; n++) {
        std::string error;
        auto image = pix::load(fs::path(args[n]).native(), error);
        if (!error.empty()) return std::printf("%s: %s\n", args[n], error.c_str()), 1;
        pix::Options options;
        options.autoLevel = n % 2 ? 3.f : 10.f;  // shapes and squares
        pix::Saved one;
        one.result = pix::convert(image, options);
        one.name = fs::path(args[n]).stem().string();
        one.blocks = 7.5f, one.spread = n % 2, one.objects = 1234, one.frames = static_cast<int>(one.result.pictures.size());
        one.length = std::accumulate(one.result.delays.begin(), one.result.delays.end(), 0);
        one.picture = pix::smallPicture(one.result);
        std::printf("%s: %zu squares, %zu shapes, %d frames\n", one.name.c_str(), one.result.rects.size(), one.result.shapes.size(), one.frames);

        check(pix::save(folder, one).empty(), "saved");
        auto list = pix::listSaved(folder);
        check(list.size() == made.size() + 1, "one more in the list, the newest first");
        auto const file = list[0];
        made.push_back(file);
        auto const began = std::chrono::steady_clock::now();
        auto front = pix::openSaved(file, false);
        auto const between = std::chrono::steady_clock::now();
        auto back = pix::openSaved(file, true);
        auto const end = std::chrono::steady_clock::now();
        using ms = std::chrono::duration<double, std::milli>;
        std::printf("  %zu KB, %.1f ms for the gallery, %.1f ms to place\n", static_cast<size_t>(fs::file_size(file) / 1024), ms(between - began).count(), ms(end - between).count());
        check(front && front->name == one.name && front->objects == 1234 && front->length == one.length && front->picture.rgba == one.picture.rgba && !one.picture.empty(), "name, numbers and small picture");
        check(back && same(one.result, back->result) && back->blocks == 7.5f && back->spread == one.spread, "everything for placing is the same");

        pix::save(folder, one);
        check(pix::listSaved(folder).size() == made.size(), "saving the same again adds nothing");
        one.blocks = 9;
        pix::save(folder, one);
        list = pix::listSaved(folder);
        check(list.size() == made.size() + 1, "another size is another one");
        fs::remove(list[0] == file ? list[1] : list[0]);
        check(pix::listSaved(folder).size() == made.size() && pix::openSaved(file, true), "deleting one leaves the others");

        // Damage.
        auto const good = bytesOf(file);
        auto const bad = folder / "bad.tmp";
        auto write = [&](std::string const& data) { std::ofstream(bad, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size())); };
        auto sum = [](std::string& data) {
            uint64_t out = 14695981039346656037ull;
            for (size_t k = 0; k + 8 < data.size(); k++) out = (out ^ static_cast<uint8_t>(data[k])) * 1099511628211ull;
            std::memcpy(data.data() + data.size() - 8, &out, 8);
        };
        int taken = 0;
        for (int k = 0; k < 60; k++) {
            write(good.substr(0, random() % good.size()));
            pix::openSaved(bad, false), taken += pix::openSaved(bad, true).has_value();
            auto data = good;
            data[random() % data.size()] ^= static_cast<char>(1 + random() % 255);
            write(data);
            pix::openSaved(bad, false), taken += pix::openSaved(bad, true).has_value();
        }
        check(!taken, "no cut off or changed file is taken");
        // Even with a sum that fits, the numbers must be safe to use.
        bool safe = true;
        size_t const behind = good.size() - std::min<size_t>(good.size(), 8 + 4 + one.name.size() + 20 + one.picture.rgba.size());
        for (int k = 0; k < 400; k++) {
            auto data = good;
            size_t const from = data.size() - behind, room = k % 2 ? std::min<size_t>(behind - 8, 400) : behind - 8;
            for (int m = 0; m < 1 + k % 3; m++) data[from + random() % room] = static_cast<char>(random());
            sum(data), write(data);
            auto got = pix::openSaved(bad, true);
            if (!got) continue;
            auto const& r = got->result;
            bool const moves = r.delays.size() > 1;
            for (auto const& q : r.rects) safe = safe && q.w > 0 && q.h > 0 && q.color >= 0 && q.color < static_cast<int>(r.tones.size()) && (!moves || !q.set || q.set < static_cast<int>(r.hidersOf.size()));
            for (auto const& s : r.shapes) safe = safe && s.kind >= 0 && s.kind < 4 && (!moves || !s.set || s.set < static_cast<int>(r.hidersOf.size()));
            for (auto const& l : r.hidersOf) for (int h : l) safe = safe && h >= 0 && h < static_cast<int>(r.hiders.size());
            if (moves) for (auto const& h : r.hiders) safe = safe && h.size() == r.delays.size();
        }
        check(safe, "what is taken is always safe to place");
        fs::remove(bad);
    }
    std::printf("savedtest: %s\n", wrong ? "FAILED" : "all checks passed");
    return wrong != 0;
}
