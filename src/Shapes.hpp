#pragma once

#include "Converter.hpp"

#include <functional>

namespace pix {
    // Turns the rectangles of a result into shapes at any angle, some of them fading out, that come closer to the original.
    // There are as many of them, or `aim` if that is not 0, and each one is seen in the same frames as a rectangle was, so no triggers are added.
    // `frames`: the original for each picture of the result, all of one size. `finer`: the same a bit larger, or nothing. With these a
    // last pass closes the slits between shapes that are too thin to be noticed at first. `progress` takes 0 to 1, `stopped` ends it early.
    // `live` gets to see what it looks like so far.
    void fitShapes(Result& out, std::vector<Image> const& frames, std::vector<Image> const& finer, int aim, double work, std::function<void(double)> const& progress, std::function<bool()> const& stopped, Live* live = nullptr);

    // How far a frame of a result is from the original, whether it is made of rectangles or of shapes. 0 is identical. Large pictures
    // are looked at in a smaller size.
    float offFrom(Result const& result, Image const& original, size_t frame);
}