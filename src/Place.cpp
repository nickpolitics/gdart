#include "Place.hpp"
#include "Spread.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <unordered_set>

using namespace geode::prelude;

namespace {
    constexpr float kBlock = 30.f;
    using pix::kSquare;
    constexpr float kGroundOffset = 90.f; // level strings count y from the ground
    // The game stops drawing objects whose middle is about 110 units off screen, however large they are.
    constexpr float kLongest = 200.f;
    // Tiny overlap, so no hairlines show between neighbors.
    constexpr float kOverlap = 0.06f;
    constexpr int kFirstGroup = 1000;
    // Scattered art gets a text where the picture is going to be. It is gone as soon as the level is played.
    constexpr int kMarkerObjects = 2;  // the text and the trigger that hides it
    constexpr float kMarkerWidth = 250.f;  // about how wide the text is at its normal size

    float unitOf(pix::Result const& picture, float blocks) {
        return blocks * kBlock / std::max(picture.width, picture.height);
    }

    int piecesOf(int pixels, float unit) {
        return std::clamp(static_cast<int>(std::ceil(pixels * unit / kLongest)), 1, pixels);
    }

    // Along the sides of a turned one, in pixels.
    CCSize sizeOf(pix::Rect const& r) {
        return CCSize{r.w - 1 + r.grow[0] + r.grow[1], r.h - 1 + r.grow[2] + r.grow[3]} / std::sqrt(2.f);
    }

    int turnedPieces(float length, float unit) {
        return std::max(1, static_cast<int>(std::ceil(length * unit / kLongest)));
    }

    struct Piece {
        int id;
        pix::Hsv tone;
        int order;
        int set;
        float x, y;  // final GD coordinates
        float w, h;
        float rotation;
    };

    std::vector<Piece> buildPieces(pix::Result const& picture, float unit, float left, float bottom) {
        std::vector<Piece> out;
        float const height = picture.height * unit;
        auto push = [&](int id, pix::Hsv const& tone, int order, int set, float x, float y, float w, float h, float rotation) {
            out.push_back({id, tone, order, set, left + x, bottom + height - y, w, h, rotation});
        };
        // These come in the right order already.
        for (auto const& s : picture.shapes) {
            int across = s.kind ? 1 : turnedPieces(s.w, unit), down = s.kind ? 1 : turnedPieces(s.h, unit);
            float const angle = s.turn / 180 * 3.14159265f, c = std::cos(angle), n = std::sin(angle);
            for (int i = 0; i < across; i++) {
                for (int j = 0; j < down; j++) {
                    float u = s.w * ((i + .5f) / across - .5f), v = s.h * ((j + .5f) / down - .5f);
                    push(pix::kShapes[s.kind], s.tone, s.layer, s.set, (s.x + u * c - v * n) * unit, (s.y + u * n + v * c) * unit, s.w * unit / across, s.h * unit / down, s.turn);
                }
            }
        }
        if (!picture.shapes.empty()) return out;

        std::vector<pix::Rect const*> order;
        order.reserve(picture.rects.size());
        for (auto const& r : picture.rects) order.push_back(&r);
        std::stable_sort(order.begin(), order.end(), [](pix::Rect const* a, pix::Rect const* b) { return a->layer < b->layer; });
        for (auto one : order) {
            auto const& r = *one;
            auto write = [&](float x, float y, float w, float h, float rotation) {
                push(kSquare, picture.tones[r.color], r.layer, r.set, x, y, w, h, rotation);
            };
            if (r.turned) {
                // Turned clockwise by 45 degrees, its width runs along x + y (right and down) and its height along x - y.
                auto size = sizeOf(r);
                int across = turnedPieces(size.width, unit), down = turnedPieces(size.height, unit);
                float u1 = r.x - r.grow[0], u2 = r.x + r.w - 1 + r.grow[1], v1 = r.y - r.grow[2], v2 = r.y + r.h - 1 + r.grow[3];
                for (int i = 0; i < across; i++) {
                    for (int j = 0; j < down; j++) {
                        float u = u1 + (u2 - u1) * (i + .5f) / across, v = v1 + (v2 - v1) * (j + .5f) / down;
                        write(((u + v) / 2 + .5f) * unit, ((u - v) / 2 + .5f) * unit, size.width * unit / across, size.height * unit / down, 45);
                    }
                }
                continue;
            }
            int across = piecesOf(r.w, unit), down = piecesOf(r.h, unit);
            for (int i = 0; i < across; i++) {
                for (int j = 0; j < down; j++) {
                    int x1 = r.x + r.w * i / across, x2 = r.x + r.w * (i + 1) / across;
                    int y1 = r.y + r.h * j / down, y2 = r.y + r.h * (j + 1) / down;
                    write((x1 + x2) * unit / 2, (y1 + y2) * unit / 2, (x2 - x1) * unit, (y2 - y1) * unit, 0);
                }
            }
        }
        return out;
    }

    // Groups that must not be given out: the low ones, which people use for their own things, and those that a trigger
    // refers to without anything being in them yet. The game itself skips those with objects.
    std::unordered_set<int> reservedGroups(LevelEditorLayer* layer) {
        std::unordered_set<int> out;
        for (int n = 1; n < kFirstGroup; n++) out.insert(n);
        for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) {
            auto trigger = typeinfo_cast<EffectGameObject*>(object);
            if (!trigger) continue;
            out.insert({trigger->m_targetGroupID, trigger->m_centerGroupID, trigger->m_targetModCenterID, trigger->m_rotationTargetID});
            if (auto chance = typeinfo_cast<ChanceTriggerGameObject*>(object)) {
                for (auto const& one : chance->m_chanceObjects) out.insert(one.m_groupID);
            }
            if (auto spawn = typeinfo_cast<SpawnTriggerGameObject*>(object)) {
                for (auto const& one : spawn->m_remapObjects) out.insert({one.m_groupID, one.m_chance});
            }
        }
        return out;
    }

    // All colors are made from one pure red channel: turn the hue, scale saturation and brightness.
    void makeRed(LevelEditorLayer* layer, int channel) {
        GJEffectManager* managers[] = {layer->m_levelSettings->m_effectManager, layer->m_effectManager};
        for (auto manager : managers) {
            if (!manager) continue;
            auto action = manager->getColorAction(channel);
            if (!action) continue;
            action->m_fromColor = action->m_toColor = action->m_color = ccColor3B{255, 0, 0};
            action->m_fromOpacity = action->m_toOpacity = action->m_currentOpacity = 1.f;
            action->m_blending = false;
            action->m_playerColor = -1;
            action->m_copyID = 0;
            manager->colorActionChanged(action);
        }
        layer->updateLevelColors();
    }
}

namespace pix {
    std::bitset<10000> scatterGroups(LevelEditorLayer* layer) {
        std::bitset<10000> out;
        for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) {
            if (object->m_objectID != kMoveTrigger) continue;
            auto trigger = typeinfo_cast<EffectGameObject*>(object);
            if (!trigger || !trigger->m_isSpawnTriggered || trigger->m_duration > 0) continue;
            // They only ever go back down and to the left, in whole steps.
            int const dx = static_cast<int>(std::lround(trigger->m_moveOffset.x)), dy = static_cast<int>(std::lround(trigger->m_moveOffset.y));
            if (dx > 0 || dy > 0 || (!dx && !dy) || dx % kSpreadStep || dy % kSpreadStep) continue;
            if (trigger->m_targetGroupID > 0 && trigger->m_targetGroupID < 10000) out.set(trigger->m_targetGroupID);
        }
        return out;
    }

    bool isScattered(GameObject* object, std::bitset<10000> const& groups) {
        if (!object->m_isNoTouch || !object->m_groups || !std::ranges::contains(kShapes, object->m_objectID)) return false;
        for (int n = 0; n < object->m_groupCount; n++) {
            int const group = (*object->m_groups)[n];
            if (group > 0 && group < 10000 && groups[group]) return true;
        }
        return false;
    }

    int countObjects(Result const& picture, float blocks, bool spread) {
        if (picture.width <= 0 || picture.height <= 0) return 0;
        float unit = unitOf(picture, blocks);
        if (!spread) {
            int count = 0;
            for (auto const& s : picture.shapes) count += s.kind ? 1 : turnedPieces(s.w, unit) * turnedPieces(s.h, unit);
            if (picture.shapes.empty()) for (auto const& r : picture.rects) count += r.turned ? turnedPieces(sizeOf(r).width, unit) * turnedPieces(sizeOf(r).height, unit) : piecesOf(r.w, unit) * piecesOf(r.h, unit);
            return count + picture.triggers;
        }
        auto pieces = buildPieces(picture, unit, 0.f, 0.f);
        std::vector<Point> points;
        points.reserve(pieces.size());
        for (auto const& p : pieces) points.push_back({p.x, p.y});
        auto plan = planSpread(points);
        int extra = plan.moveTriggers();
        if (extra > 0 && picture.delays.size() <= 1) extra++;  // one activator Spawn trigger for still images
        if (extra > 0) extra += kMarkerObjects;
        return static_cast<int>(pieces.size()) + picture.triggers + extra;
    }

    geode::Result<int> place(EditorUI* ui, Result const& picture, float blocks, bool spread) {
        auto layer = ui->m_editorLayer;
        if (layer->m_playbackMode != PlaybackMode::Not) return Err("Stop the playtest first.");
        if (picture.rects.empty() && picture.shapes.empty()) return Err("There is nothing to place.");

        int channel = layer->getNextColorChannel();
        if (channel < 1 || channel > 999) return Err("This level has no free color channel left.");

        float unit = unitOf(picture, blocks);
        auto win = CCDirector::sharedDirector()->getWinSize();
        auto middle = layer->m_objectLayer->convertToNodeSpace(ccp(win.width / 2, win.height / 2));
        // Bottom left corner on the grid.
        float left = std::round((middle.x - picture.width * unit / 2) / kBlock) * kBlock;
        float bottom = std::round((middle.y - kGroundOffset - picture.height * unit / 2) / kBlock) * kBlock;

        auto pieces = buildPieces(picture, unit, left, bottom);
        SpreadPlan plan;
        if (spread) {
            std::vector<Point> points;
            points.reserve(pieces.size());
            for (auto const& p : pieces) points.push_back({p.x, p.y});
            plan = planSpread(points);
        }
        else {
            plan.bucket.assign(pieces.size(), 0);
            plan.offsets = {{0, 0}};
        }

        auto taken = reservedGroups(layer);
        bool enough = true;
        auto newGroup = [&] {
            int group = layer->getNextFreeGroupID(taken);
            if (group < 1 || group > 9999 || !taken.insert(group).second) enough = false;
            return group;
        };
        int frames = static_cast<int>(picture.delays.size());
        bool moves = frames > 1;
        bool scattered = plan.scattered();
        int group = newGroup();               // the whole picture, to move it around
        std::vector<int> hideGroups, steps;   // some that hide objects in some frames, and one for each frame
        for (size_t n = 0; moves && n < picture.hiders.size(); n++) hideGroups.push_back(newGroup());
        for (int f = 0; moves && f < frames; f++) steps.push_back(newGroup());
        int begin = (moves || scattered) ? newGroup() : 0;
        std::vector<int> scatterGroups(plan.offsets.size(), 0);
        for (size_t b = 1; b < plan.offsets.size(); b++) scatterGroups[b] = newGroup();
        int const marker = scattered ? newGroup() : 0;
        if (!enough) return Err("This level has not enough free groups left.");

        // Later frames get an editor layer of their own, so the first one stays visible while building.
        // Spawn-triggered triggers get their own layer as well.
        int hidden = 0;
        if (moves || scattered) {
            for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) hidden = std::max<int>(hidden, object->m_editorLayer);
            hidden = std::max<int>(hidden, layer->m_currentLayer) + 1;
        }
        int triggerLayer = moves ? hidden + 1 : hidden;

        std::string objects;
        // From the bottom up, so that every Z layer gets a slice of the picture.
        int const total = static_cast<int>(pieces.size());
        int below = 0;
        float maxArtY = bottom + picture.height * unit;
        for (size_t idx = 0; idx < pieces.size(); idx++) {
            auto const& p = pieces[idx];
            int const b = plan.bucket[idx];
            auto const off = plan.offsets[b];
            double const px = static_cast<double>(p.x) + off.dx;
            double const py = static_cast<double>(p.y) + off.dy;
            maxArtY = std::max(maxArtY, static_cast<float>(py));

            auto hsv = fmt::format("{}a{:.2f}a{:.2f}a0a0", p.tone.h, p.tone.s / 100.f, p.tone.v / 100.f);
            // 21/22 channels, 41-44 HSV, 24/25 Z layer and order, 121 no touch, 64/67 no fade or enter effect, 128/129 size
            fmt::format_to(
                std::back_inserter(objects),
                "1,{},2,{:.4f},3,{:.4f},21,{},22,{},41,1,42,1,43,{},44,{},24,{},25,{},121,1,64,1,67,1,128,{:.3f},129,{:.3f}",
                p.id, px, py, channel, channel, hsv, hsv,
                zLayerOf(below++, total), p.order + 1, std::ceil((p.w + kOverlap) / kBlock * 1000) / 1000, std::ceil((p.h + kOverlap) / kBlock * 1000) / 1000
            );
            if (p.rotation != 0) fmt::format_to(std::back_inserter(objects), ",6,{}", p.rotation);
            fmt::format_to(std::back_inserter(objects), ",57,{}", group);
            if (b > 0) fmt::format_to(std::back_inserter(objects), ".{}", scatterGroups[b]);
            if (moves && p.set) {
                for (int hider : picture.hidersOf[p.set]) fmt::format_to(std::back_inserter(objects), ".{}", hideGroups[hider]);
                if (!picture.sets[p.set][0]) fmt::format_to(std::back_inserter(objects), ",20,{}", hidden);
            }
            objects += ';';
        }

        if (moves || scattered) {
            // One trigger waits for the player. It snaps any scattered buckets back into place, and for animations
            // hides all later frames and starts the loop.
            float const x = std::max(15.f, left - 600.f);
            float const y = std::max(bottom + picture.height * unit, 300.f) + 60.f;
            // Spawn-triggered triggers can sit anywhere: keep them outside the art's cells and spaced out to avoid section lag.
            float const gridX = x + kBlock;
            float const gridY = (gridX <= left - 4 * kSpreadMargin)
                ? y
                : std::ceil((maxArtY + kSpreadMargin) / kBlock) * kBlock;
            int spawnedIndex = 0;

            auto trigger = [&](int id, std::string const& props, int in, bool multi) {
                float tx = x, ty = y;
                if (in) {
                    if (spread) {
                        auto pos = spreadTriggerPos(gridX, gridY, spawnedIndex++);
                        tx = pos.x, ty = pos.y;
                    }
                    else {
                        tx = x + kBlock, ty = y;
                    }
                }
                // 36 is trigger, 57 group, 62 spawn triggered, 87 multi trigger, 20 editor layer
                fmt::format_to(std::back_inserter(objects), "1,{},2,{:.1f},3,{:.1f},36,1", id, tx, ty);
                if (in) fmt::format_to(std::back_inserter(objects), ",57,{},62,1{},20,{}", in, multi ? ",87,1" : "", triggerLayer);
                objects += props;
                objects += ';';
            };
            auto toggle = [&](size_t hider, bool on, int in) {
                trigger(1049, fmt::format(",51,{}{}", hideGroups[hider], on ? ",56,1" : ""), in, true);
            };
            // The game looks at triggers 240 times a second. Aiming between two of these moments always hits the same one.
            auto spawn = [&](int target, int time, int in) {
                trigger(1268, fmt::format(",51,{},63,{:.4f}", target, std::max(0., (std::round(time * 0.24) - 0.5) / 240)), in, true);
            };

            spawn(begin, 0, 0);
            if (scattered) {
                float const size = std::clamp(picture.width * unit * .6f / kMarkerWidth, .25f, 1.5f);
                // On top of everything. 31 is the text "image center" in base64, 32 the size.
                fmt::format_to(std::back_inserter(objects), "1,914,2,{:.1f},3,{:.1f},24,11,25,9999,121,1,64,1,67,1,32,{:.2f},57,{}.{},31,aW1hZ2UgY2VudGVy;",
                    left + picture.width * unit / 2, bottom + picture.height * unit / 2, size, group, marker);
                trigger(1049, fmt::format(",51,{}", marker), begin, false);
            }
            for (size_t b = 1; b < plan.offsets.size(); b++) {
                auto const off = plan.offsets[b];
                std::string props = fmt::format(",51,{},10,0", scatterGroups[b]);
                if (off.dx != 0) fmt::format_to(std::back_inserter(props), ",28,{}", -off.dx);
                if (off.dy != 0) fmt::format_to(std::back_inserter(props), ",29,{}", -off.dy);
                trigger(kMoveTrigger, props, begin, false);
            }
            if (moves) {
                for (size_t n = 0; n < picture.hiders.size(); n++) {
                    if (picture.hiders[n][0]) toggle(n, false, begin);
                }
                spawn(steps[0], 0, begin);
                int time = 0;
                for (int f = 0; f < frames; f++) {
                    auto before = (f + frames - 1) % frames;
                    for (size_t n = 0; n < picture.hiders.size(); n++) {
                        if (picture.hiders[n][f] != picture.hiders[n][before]) toggle(n, !picture.hiders[n][f], steps[f]);
                    }
                    time += picture.delays[f];
                    spawn(steps[(f + 1) % frames], time, steps[0]);
                }
            }
        }

        makeRed(layer, channel);
        auto created = layer->createObjectsFromString(objects, true, true);
        if (!created || !created->count()) return Err("The game did not create any objects.");
        auto placed = CCArray::create();
        placed->addObjectsFromArray(created);
        // Linked, as with the button in the game: whoever clicks, moves or deletes one gets all, also what is hidden and the triggers.
        if (placed->count() > 1) layer->groupStickyObjects(placed);
        layer->addToUndoList(UndoObject::createWithArray(placed, UndoCommand::Paste), false);
        layer->updateLevelColors();

        ui->deselectAll();
        ui->selectObjects(placed, true);
        ui->updateButtons();
        ui->updateObjectInfoLabel();
        int count = placed->count();
        log::info("placed {} of {} objects, {} frames, {} triggers, {} spread buckets, channel {}, group {}",
            count, countObjects(picture, blocks, spread), frames, picture.triggers, plan.offsets.size(), channel, group);
        return Ok(count);
    }
}
