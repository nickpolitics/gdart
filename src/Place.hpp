#pragma once

#include "Converter.hpp"

#include <Geode/Geode.hpp>

#include <bitset>

namespace pix {
    constexpr int kSquare = 211;  // plain square, one block large, fully recolorable
    constexpr int kShapes[] = {kSquare, 1011, 1012, 1013};  // for each kind of Shape, all one block large and on the same texture as the square
    constexpr int kMoveTrigger = 901;

    // Puts the picture in the middle of the screen as one undo step. `blocks` is the length of its longest side.
    // Animations start by themselves shortly before the picture comes into view, and loop.
    // When `spread` is true, an optional post-placement pass spaces out dense grid cells so blocks don't get
    // overcrowded in the editor, and snaps them back into place with instant Move triggers on play.
    // Returns the number of objects.
    geode::Result<int> place(EditorUI* ui, Result const& picture, float blocks, bool spread = true);
    // Objects it will take at this size: very large rectangles are cut up, and dense art may add Move triggers.
    int countObjects(Result const& picture, float blocks, bool spread = true);
    // The groups of all art in the level that lies apart until it is played, and whether an object belongs to one of them.
    std::bitset<10000> scatterGroups(LevelEditorLayer* layer);
    bool isScattered(GameObject* object, std::bitset<10000> const& groups);
}
