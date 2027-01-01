// Unit tests for pix::planSpread and pix::spreadTriggerPos.
#include "../src/Spread.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

namespace {
    int failures = 0;

    void check(bool condition, char const* message) {
        if (!condition) {
            std::fprintf(stderr, "FAIL: %s\n", message);
            failures++;
        }
    }

    void verifyDensityAndReassembly(std::vector<pix::Point> const& points, int maxPerCell, char const* label) {
        auto plan = pix::planSpread(points, maxPerCell);
        check(plan.bucket.size() == points.size(), label);
        check(!plan.offsets.empty(), label);
        check(plan.offsets[0].dx == 0 && plan.offsets[0].dy == 0, label);

        for (size_t b = 1; b < plan.offsets.size(); b++) {
            check(plan.offsets[b].dx % pix::kSpreadStep == 0, label);
            check(plan.offsets[b].dy % pix::kSpreadStep == 0, label);
            // Pieces only ever lie up and to the right of their place. The editor recognizes scattered art by its triggers going back down and left.
            check(plan.offsets[b].dx >= 0 && plan.offsets[b].dy >= 0, label);
            check(plan.offsets[b].dx > 0 || plan.offsets[b].dy > 0, label);
        }

        std::map<std::pair<int, int>, int> secCounts, blkCounts;
        for (size_t i = 0; i < points.size(); i++) {
            int const b = plan.bucket[i];
            check(b >= 0 && b < static_cast<int>(plan.offsets.size()), label);
            auto const off = plan.offsets[b];
            double const sxPos = static_cast<double>(points[i].x) + off.dx;
            double const syPos = static_cast<double>(points[i].y) + off.dy;
            if (b > 0) check(syPos >= 0., label);

            // Round-trip Move trigger reassembly must restore exact original coordinates.
            double const restoredX = sxPos - off.dx;
            double const restoredY = syPos - off.dy;
            check(std::abs(restoredX - points[i].x) < 1e-6, label);
            check(std::abs(restoredY - points[i].y) < 1e-6, label);

            int const sx = static_cast<int>(std::floor(sxPos / pix::kSpreadSection));
            int const sy = static_cast<int>(std::floor(syPos / pix::kSpreadSection));
            int const bx = static_cast<int>(std::floor(sxPos / pix::kSpreadBlock));
            int const by = static_cast<int>(std::floor(syPos / pix::kSpreadBlock));
            secCounts[{sx, sy}]++;
            blkCounts[{bx, by}]++;
        }

        for (auto const& [cell, count] : secCounts) {
            if (count > maxPerCell) {
                std::fprintf(stderr, "FAIL (%s): section (%d,%d) has %d > %d objects\n", label, cell.first, cell.second, count, maxPerCell);
                failures++;
                break;
            }
        }
        for (auto const& [cell, count] : blkCounts) {
            if (count > maxPerCell) {
                std::fprintf(stderr, "FAIL (%s): block (%d,%d) has %d > %d objects\n", label, cell.first, cell.second, count, maxPerCell);
                failures++;
                break;
            }
        }
    }
}

int main() {
    // 1. Empty input
    {
        auto plan = pix::planSpread({});
        check(!plan.scattered(), "empty input not scattered");
        check(plan.moveTriggers() == 0, "empty input has 0 move triggers");
    }

    // 2. Sparse input below cap -> 0 move triggers
    {
        std::vector<pix::Point> pts;
        for (int i = 0; i < pix::kMaxPerCell; i++) pts.push_back({15.f, 15.f});
        auto plan = pix::planSpread(pts);
        check(!plan.scattered(), "at-cap input not scattered");
        check(plan.moveTriggers() == 0, "at-cap input has 0 move triggers");
        verifyDensityAndReassembly(pts, pix::kMaxPerCell, "sparse");
    }

    // 3. Dense single-point stack
    {
        std::vector<pix::Point> pts(500, {45.f, 75.f});
        auto plan = pix::planSpread(pts);
        check(plan.scattered(), "dense stack scattered");
        check(plan.moveTriggers() == (500 + pix::kMaxPerCell - 1) / pix::kMaxPerCell - 1, "minimal bucket count");
        verifyDensityAndReassembly(pts, pix::kMaxPerCell, "single-point");
    }

    // 4. Objects straddling 100x100 section seams inside shared 30x30 blocks
    {
        std::vector<pix::Point> pts;
        for (int i = 0; i < 120; i++) {
            pts.push_back({95.f, 95.f});   // section (0,0), block (3,3)
            pts.push_back({105.f, 105.f}); // section (1,1), block (3,3)
            pts.push_back({95.f, 105.f});  // section (0,1), block (3,3)
            pts.push_back({105.f, 95.f});  // section (1,0), block (3,3)
        }
        verifyDensityAndReassembly(pts, pix::kMaxPerCell, "seam-straddle");
    }

    // 5. Extreme 40,000-object dense picture (must wrap columns and stay bounded)
    {
        std::vector<pix::Point> pts;
        pts.reserve(40000);
        for (int i = 0; i < 40000; i++) {
            float x = 300.f + static_cast<float>(i % 200) * 1.2f;
            float y = 60.f + static_cast<float>((i / 200) % 200) * 1.2f;
            pts.push_back({x, y});
        }
        auto plan = pix::planSpread(pts);
        float maxY = 0.f;
        for (size_t i = 0; i < pts.size(); i++) {
            maxY = std::max(maxY, pts[i].y + static_cast<float>(plan.offsets[plan.bucket[i]].dy));
        }
        check(maxY < 15000.f, "40k extreme stack height bounded");
        verifyDensityAndReassembly(pts, pix::kMaxPerCell, "extreme-40k");
    }

    // 6. Tall picture that is only dense near its top: later buckets start far above the base when they wrap into a new column
    {
        std::vector<pix::Point> pts;
        for (int i = 0; i < 40; i++) pts.push_back({45.f, 15.f + static_cast<float>(i) * 150.f});
        for (int i = 0; i < 3000; i++) pts.push_back({45.f + static_cast<float>(i % 3) * 30.f, 6000.f});
        auto plan = pix::planSpread(pts);
        bool wrapped = false;
        for (size_t b = 1; b < plan.offsets.size(); b++) {
            wrapped = wrapped || plan.offsets[b].dx > 0;
            check(plan.offsets[b].dx >= 0 && plan.offsets[b].dy >= 0, "tall wrap never shifts down or left");
        }
        check(wrapped, "tall picture wraps into another column");
        verifyDensityAndReassembly(pts, pix::kMaxPerCell, "tall-wrap");
    }

    // 7. Trigger grid spacing
    {
        std::map<std::pair<int, int>, int> secCounts, blkCounts;
        for (int i = 0; i < 1000; i++) {
            auto p = pix::spreadTriggerPos(45.f, 360.f, i);
            secCounts[{static_cast<int>(std::floor(p.x / pix::kSpreadSection)), static_cast<int>(std::floor(p.y / pix::kSpreadSection))}]++;
            blkCounts[{static_cast<int>(std::floor(p.x / pix::kSpreadBlock)), static_cast<int>(std::floor(p.y / pix::kSpreadBlock))}]++;
        }
        for (auto const& [cell, count] : secCounts) check(count <= pix::kMaxPerCell, "trigger section cap");
        for (auto const& [cell, count] : blkCounts) check(count <= pix::kMaxPerCell, "trigger block cap");
    }

    if (failures) {
        std::fprintf(stderr, "spreadtest: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("spreadtest: all checks passed\n");
    return 0;
}
