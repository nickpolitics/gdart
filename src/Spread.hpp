#pragma once

// Small, optional post-placement layout pass (toggled in Advanced) that spaces out dense grid cells so
// blocks don't get overcrowded in the editor, then snaps overflow pieces back into place with instant
// Move triggers on play. Self-contained plumbing covered by spreadtest; no converter coupling needed.

#include <vector>

namespace pix {
    constexpr float kSpreadBlock = 30.f;      // one Geometry Dash editor grid square
    constexpr float kSpreadSection = 100.f;   // one Geometry Dash spatial section
    constexpr int kSpreadStep = 300;          // lcm(30, 100): shifting by multiples preserves both block and section grids
    constexpr int kMaxPerCell = 60;           // max objects in any 30x30 block or 100x100 section to keep sections light and smooth
    constexpr float kSpreadMargin = 120.f;    // minimum gap between buckets (> 1 full 100-unit section, 4 blocks)
    constexpr float kMaxStackHeight = 9000.f; // 300 blocks; wraps into a new column past this to stay well under GD's height limit

    struct Point {
        float x = 0, y = 0;
    };

    // Exact integer GD-unit offset for one scatter bucket (multiples of kSpreadStep = 300).
    // Objects in bucket `b` are placed at (x + dx, y + dy), and a Move trigger shifts them back by (-dx, -dy).
    struct Offset {
        int dx = 0, dy = 0;
    };

    struct SpreadPlan {
        // Bucket index for each input point (same length as input). Bucket 0 always stays at (0, 0).
        std::vector<int> bucket;
        // One offset per bucket. Size is 1 when nothing needed to be scattered.
        std::vector<Offset> offsets;

        bool scattered() const { return offsets.size() > 1; }
        // Number of Move triggers needed (one per shifted bucket b >= 1).
        int moveTriggers() const { return offsets.size() > 1 ? static_cast<int>(offsets.size()) - 1 : 0; }
    };

    // Partitions `points` (in final GD coordinates) into buckets so that no bucket exceeds `maxPerCell`
    // objects in any 100x100 GD section or any 30x30 editor block, and computes non-overlapping offsets
    // for buckets >= 1.
    SpreadPlan planSpread(std::vector<Point> const& points, int maxPerCell = kMaxPerCell);

    // Returns a spaced position for the `index`-th spawn-triggered trigger so large trigger stacks
    // (Move triggers and animation triggers) also stay under `maxPerCell` per block and section.
    Point spreadTriggerPos(float baseX, float baseY, int index, int maxPerCell = kMaxPerCell);
}
