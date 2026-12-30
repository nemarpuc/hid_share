// SPDX-License-Identifier: MIT
#pragma once

#include <cmath>
#include <cstdint>

namespace hids {

// Turns the fractions of a wheel notch a touchpad reports into whole notches.
// A notch goes out once half of it has been covered, so scrolling starts early,
// and what is left of one direction never delays the other.
class Notches {
  public:
    [[nodiscard]] int32_t take(const double delta) noexcept {
        if (delta == 0.0)
            return 0;
        if (delta * last_ < 0.0)
            rest_ = 0.0;
        last_ = delta;
        rest_ += delta;
        const double whole = std::round(rest_);
        rest_ -= whole;
        return static_cast<int32_t>(whole);
    }
    void reset() noexcept { rest_ = last_ = 0.0; }

  private:
    double rest_{};
    double last_{};
};

} // namespace hids
