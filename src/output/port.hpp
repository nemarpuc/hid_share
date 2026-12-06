// SPDX-License-Identifier: MIT
#pragma once

#include "hid_share/config.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hids {

// How a target is reached: a phone over Android Open Accessory (libaoahid), or
// a microcontroller board on a serial port (libmimusb).
enum class Transport : uint8_t { aoa, mim };

struct TargetInfo {
    Transport transport{Transport::aoa};
    // What the target is called in the config: a phone's USB serial, a board's mim-<port>.
    std::string serial;
    std::string product;
    // A board's serial port; empty for a phone.
    std::string detail;
};

// The mouse has this many buttons on every target.
inline constexpr unsigned mouse_buttons = 5;

// What a scan may look at. Phones are found by sending AOA request 51 to every
// USB device, and boards by sending a message to every serial port that could be
// one, so each happens only when there is a reason.
struct ScanRequest {
    bool phones{};
    bool probe_boards{};
    // Serial ports of boards that have a file; they are listed without being probed.
    std::vector<std::string> board_ports;
};

// The inputs every target is given.
enum NodeKind : uint8_t { node_mouse, node_keyboard, node_media };
inline constexpr size_t node_kinds = 3;
[[nodiscard]] constexpr uint8_t node_bit(const NodeKind kind) noexcept {
    return static_cast<uint8_t>(1U << kind);
}

// What Hub::start_proxy returns when a target has no ADB interface to serve or
// is not open. The same value as the proxy library's ERR_ARGUMENT.
inline constexpr int proxy_refused = -1;

// One open target. Every call is made by one thread at a time, with the link's
// lock held. A call that returns false has failed, and error() says why.
class Port {
  public:
    Port() = default;
    Port(const Port&) = delete;
    Port& operator=(const Port&) = delete;
    virtual ~Port() = default;

    [[nodiscard]] virtual bool mouse_move(int32_t dx, int32_t dy) = 0;
    [[nodiscard]] virtual bool mouse_scroll(int32_t wheel, int32_t pan) = 0;
    [[nodiscard]] virtual bool button(unsigned button, bool down) = 0;
    [[nodiscard]] virtual bool key(uint16_t usage, bool down) = 0;
    [[nodiscard]] virtual bool media(uint16_t usage, bool down) = 0;
    // Sends the reports the calls above set on the Nodes in `nodes` (a set of
    // node_bit), all queued before any is waited on.
    [[nodiscard]] virtual bool flush(uint8_t nodes) = 0;

    // Serves the target's ADB interface on 127.0.0.1:port. Returns the proxy's
    // code (0 on success); held is set when another program holds the
    // interface, and absent when the target exposes none.
    [[nodiscard]] virtual int start_proxy(uint16_t port, bool& held, bool& absent) = 0;
    virtual void stop_proxy() = 0;

    // Neutral reports, then the unregistration. The Port is not used after.
    virtual void close() = 0;
    [[nodiscard]] virtual std::string error() const = 0;
    // False when the link has failed without a call failing (an unplugged serial port).
    [[nodiscard]] virtual bool healthy() { return true; }
};

// One way of reaching targets: finds them, and opens one.
class Backend {
  public:
    Backend() = default;
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;
    virtual ~Backend() = default;

    [[nodiscard]] virtual const char* name() const noexcept = 0;
    // Empty on success.
    [[nodiscard]] virtual std::string start() = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual std::vector<TargetInfo> scan(const ScanRequest& request,
                                                       std::string& error) = 0;
    // Opens the target at `index` of the last scan() on link slot `slot`, with the
    // mouse, keyboard and media keys registered. A board takes `mim`; a phone ignores it.
    [[nodiscard]] virtual std::unique_ptr<Port> open(size_t index, int slot, const MimDevice& mim,
                                                     std::string& error) = 0;
};

[[nodiscard]] std::unique_ptr<Backend> make_aoa_backend();
[[nodiscard]] std::unique_ptr<Backend> make_mim_backend();

} // namespace hids
