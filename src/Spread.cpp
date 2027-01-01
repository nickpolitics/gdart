#include "Spread.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>

namespace pix {
namespace {
    struct CellKey {
        int b, x, y;
        bool operator==(CellKey const&) const = default;
    };

    struct CellHash {
        size_t operator()(CellKey const& k) const noexcept {
            size_t h = static_cast<size_t>(k.b) * 73856093u;
            h ^= static_cast<size_t>(k.x) * 19349663u;
            h ^= static_cast<size_t>(k.y) * 83492791u;
            return h;
        }
    };

    struct GridKey {
        int x, y;
        bool operator==(GridKey const&) const = default;
    };

    struct GridHash {
        size_t operator()(GridKey const& k) const noexcept {
            return (static_cast<size_t>(k.x) * 73856093u) ^ (static_cast<size_t>(k.y) * 19349663u);
        }
    };

    int roundUpStep(float value) {
        return static_cast<int>(std::ceil(value / static_cast<float>(kSpreadStep))) * kSpreadStep;
    }
}

    SpreadPlan planSpread(std::vector<Point> const& points, int maxPerCell) {
        SpreadPlan plan;
        plan.bucket.resize(points.size(), 0);
        if (points.empty()) {
            plan.offsets = {{0, 0}};
            return plan;
        }
        maxPerCell = std::max(1, maxPerCell);

        std::unordered_map<CellKey, int, CellHash> secCount, blkCount;
        std::unordered_map<GridKey, int, GridHash> nextSec, nextBlk;
        int maxBucket = 0;

        for (size_t i = 0; i < points.size(); i++) {
            int const sx = static_cast<int>(std::floor(points[i].x / kSpreadSection));
            int const sy = static_cast<int>(std::floor(points[i].y / kSpreadSection));
            int const bx = static_cast<int>(std::floor(points[i].x / kSpreadBlock));
            int const by = static_cast<int>(std::floor(points[i].y / kSpreadBlock));

            GridKey const sKey{sx, sy};
            GridKey const bKey{bx, by};
            int& sNext = nextSec[sKey];
            int& bNext = nextBlk[bKey];
            int b = std::max(sNext, bNext);
            while (secCount[{b, sx, sy}] >= maxPerCell || blkCount[{b, bx, by}] >= maxPerCell) b++;

            secCount[{b, sx, sy}]++;
            blkCount[{b, bx, by}]++;
            while (secCount[{sNext, sx, sy}] >= maxPerCell) sNext++;
            while (blkCount[{bNext, bx, by}] >= maxPerCell) bNext++;

            plan.bucket[i] = b;
            if (b > maxBucket) maxBucket = b;
        }

        int const buckets = maxBucket + 1;
        plan.offsets.assign(static_cast<size_t>(buckets), {0, 0});
        if (buckets <= 1) return plan;

        constexpr float kInf = std::numeric_limits<float>::infinity();
        std::vector<float> minX(buckets, kInf), maxX(buckets, -kInf);
        std::vector<float> minY(buckets, kInf), maxY(buckets, -kInf);
        std::vector<char> used(buckets, 0);
        float allMinX = kInf, allMinY = kInf;

        for (size_t i = 0; i < points.size(); i++) {
            int const b = plan.bucket[i];
            float const x = points[i].x, y = points[i].y;
            used[b] = 1;
            minX[b] = std::min(minX[b], x);
            maxX[b] = std::max(maxX[b], x);
            minY[b] = std::min(minY[b], y);
            maxY[b] = std::max(maxY[b], y);
            allMinX = std::min(allMinX, x);
            allMinY = std::min(allMinY, y);
        }

        // Bucket 0 stays in place. Later buckets stack upward in exact 300-unit steps (lcm of 30 and 100),
        // wrapping into a new column to the right only if the vertical stack grows very tall.
        float const baseY = std::max(0.f, allMinY);
        int colDx = 0;
        float colTopY = used[0] ? maxY[0] : baseY;
        float colMaxX = used[0] ? maxX[0] : allMinX;
        int colCount = used[0] ? 1 : 0;

        for (int b = 1; b < buckets; b++) {
            if (!used[b]) continue;
            float const needY = std::max(colTopY + kSpreadMargin, 0.f);
            // Never down, even if the bucket starts far above: what is scattered is recognized by triggers that go back down and left.
            int dy = std::max(0, roundUpStep(needY - minY[b]));
            float const newTopY = maxY[b] + static_cast<float>(dy);

            if (colCount > 0 && newTopY > baseY + kMaxStackHeight) {
                colDx = roundUpStep(colMaxX + kSpreadMargin - allMinX);
                dy = std::max(0, roundUpStep(baseY - minY[b]));
                colTopY = maxY[b] + static_cast<float>(dy);
                colMaxX = maxX[b] + static_cast<float>(colDx);
                colCount = 1;
            }
            else {
                colTopY = newTopY;
                colMaxX = std::max(colMaxX, maxX[b] + static_cast<float>(colDx));
                colCount++;
            }
            plan.offsets[b] = {colDx, dy};
        }

        return plan;
    }

    Point spreadTriggerPos(float baseX, float baseY, int index, int maxPerCell) {
        maxPerCell = std::max(1, maxPerCell);
        // At most 4 vertical 30-unit blocks can fall inside a single 100-unit GD section.
        int const perBlock = std::max(1, maxPerCell / 4);
        int const row = std::max(0, index) / perBlock;
        int const maxRows = std::max(1, static_cast<int>(kMaxStackHeight / kSpreadBlock));
        int const col = row / maxRows;
        int const rowInCol = row % maxRows;
        return {
            baseX + static_cast<float>(col) * kSpreadMargin,
            baseY + static_cast<float>(rowInCol) * kSpreadBlock,
        };
    }
}
