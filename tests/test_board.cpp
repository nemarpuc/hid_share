// SPDX-License-Identifier: MIT
// The board path against libmimusb's simulated board (the firmware core, run on this PC, on a
// pseudo-terminal): the Nodes reach the target as reports, and its USB strings and ids come from
// the device file.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "third_party/doctest.h"

#include "port.hpp"

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>

#include <vector>

extern "C" {
#include "fake_board.h"
}

using namespace hids;

namespace {

std::string g_pty;

bool start_board() {
    static const bool started = [] {
        const int master = posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
            return false;
        const char* name = ptsname(master);
        if (name == nullptr)
            return false;
        g_pty = name;
        termios tio{};
        tcgetattr(master, &tio);
        cfmakeraw(&tio);
        tcsetattr(master, TCSANOW, &tio);
        fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
        return fake_board_start(master) == 0;
    }();
    return started;
}

MimDevice board() {
    MimDevice mim;
    mim.port = g_pty;
    mim.baud = 3000000;
    return mim;
}

std::vector<uint8_t> next(const uint8_t address) {
    fake_transfer_t transfer{};
    if (fake_board_wait_transfer(address, &transfer, 2000) == 0)
        return {};
    return {transfer.data, transfer.data + transfer.length};
}

bool any_set(const std::vector<uint8_t>& bytes) {
    for (const uint8_t b : bytes)
        if (b != 0)
            return true;
    return false;
}

} // namespace

TEST_CASE("the three Nodes reach the target as reports") {
    REQUIRE(start_board());
    const std::unique_ptr<Backend> backend = make_mim_backend();
    REQUIRE(backend->start().empty());
    ScanRequest request;
    request.board_ports = {g_pty};
    std::string error;
    REQUIRE(backend->scan(request, error).size() == 1);

    MimDevice mim = board();
    mim.vendor_id = 0x1234;
    mim.product_id = 0x5678;
    std::unique_ptr<Port> port = backend->open(0, 0, mim, error);
    INFO(error);
    REQUIRE(port != nullptr);
    CHECK(fake_board_mounted() == 1);
    CHECK(fake_board_interface_count() == 3);
    const uint8_t* device = fake_board_device_descriptor();
    REQUIRE(device != nullptr);
    CHECK((device[8] | (device[9] << 8)) == 0x1234);
    CHECK((device[10] | (device[11] << 8)) == 0x5678);

    fake_board_clear_transfers();
    REQUIRE(port->mouse_move(5, -3));
    REQUIRE(port->flush(node_bit(node_mouse)));
    // Buttons, X and Y as 16-bit values, wheel, pan: no Report ID.
    CHECK(next(0x81) == std::vector<uint8_t>{0x00, 0x05, 0x00, 0xFD, 0xFF, 0x00, 0x00});

    REQUIRE(port->key(0x04, true));
    REQUIRE(port->flush(node_bit(node_keyboard)));
    CHECK(any_set(next(0x82)));

    REQUIRE(port->media(0xCD, true));
    REQUIRE(port->flush(node_bit(node_media)));
    CHECK(any_set(next(0x83)));

    port->close();
    backend->stop();
}
