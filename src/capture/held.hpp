// SPDX-License-Identifier: MIT
#pragma once

#include <bitset>
#include <cstddef>

namespace hids {

// The keys (or buttons) held down, as a backend that both watches the input and
// takes it sees them. What is held when the input is taken was pressed on the
// computer, so its release goes to the computer too, or it would stay held there.
// Index 0 is never a key.
template <size_t N> class Held {
  public:
    // True when this is a change; a repeat, or an index out of range, is not.
    bool change(const size_t index, const bool down) {
        if (index == 0 || index >= N || held_[index] == down)
            return false;
        held_[index] = down;
        return true;
    }

    [[nodiscard]] bool down(const size_t index) const { return index < N && held_[index]; }

    void forget(const size_t index) {
        if (index < N)
            held_[index] = false;
    }

    // The input is taken: what is held now belongs to the computer.
    void begin_grab() { pass_ = held_; }

    // An event the hook caught while the input is taken. True when it is the
    // release of something pressed before, which is let through to the
    // computer (and is no longer held). A press means that release was missed:
    // this press, and what follows, is the device's.
    bool computer_release(const size_t index, const bool down) {
        if (index >= N || !pass_[index])
            return false;
        pass_[index] = false;
        if (down)
            return false;
        held_[index] = false;
        return true;
    }

    // An event that came by the watching path while the input is taken, which
    // the hook should have caught. True when it is the release of something
    // pressed before, that the system had queued before the hook was there
    // (the click on the window's switch button): it reached the computer.
    // False means the system removed the hook.
    bool queued_release(const size_t index, const bool down) {
        if (down || index >= N || !pass_[index])
            return false;
        pass_[index] = false;
        return true;
    }

  private:
    std::bitset<N> held_{};
    std::bitset<N> pass_{};
};

} // namespace hids
