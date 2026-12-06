// SPDX-License-Identifier: MIT
#include "tray.hpp"

#include <algorithm>
#include <cmath>

namespace hids {
namespace {

// Distance from (x, y) to the segment a-b.
float segment_distance(const float x, const float y, const float ax, const float ay, const float bx,
                       const float by) {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.0F, 1.0F);
    return std::hypot(x - (ax + t * dx), y - (ay + t * dy));
}

// Coverage (0 to 1) of a stroke `half` wide around a distance.
float stroke(const float distance, const float half) {
    return std::clamp(half + 0.5F - distance, 0.0F, 1.0F);
}

} // namespace

// A black rounded square holding two white arrows, one each way: input that
// goes over to another machine and comes back.
std::vector<uint32_t> tray_icon_pixels(const int size) {
    std::vector<uint32_t> pixels(static_cast<size_t>(size) * static_cast<size_t>(size), 0U);
    const auto s = static_cast<float>(size);
    const float radius = s * 0.22F;
    const float half = std::max(0.9F, s * 0.055F);
    for (int row = 0; row < size; ++row) {
        for (int column = 0; column < size; ++column) {
            const float x = static_cast<float>(column) + 0.5F;
            const float y = static_cast<float>(row) + 0.5F;
            // The rounded square: distance outside its rounded edge.
            const float qx = std::max(std::abs(x - s / 2.0F) - (s / 2.0F - radius), 0.0F);
            const float qy = std::max(std::abs(y - s / 2.0F) - (s / 2.0F - radius), 0.0F);
            const float body = std::clamp(radius + 0.5F - std::hypot(qx, qy), 0.0F, 1.0F);
            if (body <= 0.0F)
                continue;
            // The arrows: a shaft and two strokes of a head each.
            const float top = s * 0.37F;
            const float bottom = s * 0.63F;
            const float left = s * 0.24F;
            const float right = s * 0.76F;
            const float head = s * 0.13F;
            float mark = 0.0F;
            mark = std::max(mark, stroke(segment_distance(x, y, left, top, right, top), half));
            mark = std::max(
                mark, stroke(segment_distance(x, y, right, top, right - head, top - head), half));
            mark = std::max(
                mark, stroke(segment_distance(x, y, right, top, right - head, top + head), half));
            mark =
                std::max(mark, stroke(segment_distance(x, y, left, bottom, right, bottom), half));
            mark = std::max(
                mark,
                stroke(segment_distance(x, y, left, bottom, left + head, bottom - head), half));
            mark = std::max(
                mark,
                stroke(segment_distance(x, y, left, bottom, left + head, bottom + head), half));
            const auto alpha = static_cast<uint32_t>(std::lround(body * 255.0F));
            const auto grey = static_cast<uint32_t>(std::lround(mark * 255.0F));
            pixels[static_cast<size_t>(row) * static_cast<size_t>(size) +
                   static_cast<size_t>(column)] = (alpha << 24) | (grey << 16) | (grey << 8) | grey;
        }
    }
    return pixels;
}

} // namespace hids
