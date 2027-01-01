#pragma once

// Finished imports as files, so they can be placed again without the original. Knows nothing about Geometry Dash.

#include "Converter.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pix {
    constexpr int kSavedPicture = 96;  // longest side of the small picture in the gallery

    struct Saved {
        std::string name;
        float blocks = 8;      // the size it was placed at
        bool spread = true;
        int objects = 0, frames = 1, length = 0;  // milliseconds
        Image picture;         // small, for the gallery
        // Everything that is needed to place it. There are no pictures in it and nothing that is only of use while converting.
        Result result;
    };

    // The same import at the same size replaces the one before and moves to the front. Returns what went wrong, or nothing.
    std::string save(std::filesystem::path const& folder, Saved const& import);
    // Without `whole` the result stays empty, which is much faster. Nothing if the file is damaged.
    std::optional<Saved> openSaved(std::filesystem::path const& file, bool whole);
    // The newest first.
    std::vector<std::filesystem::path> listSaved(std::filesystem::path const& folder);
    // The small picture of a result. Animations show their middle, as many start with a black or empty frame.
    Image smallPicture(Result const& result);
}
