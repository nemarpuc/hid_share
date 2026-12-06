// SPDX-License-Identifier: MIT
//
// hid_share: sends one command to the running daemon and prints its answer.
#include "control.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

const char* const usage = "usage: hid_share COMMAND\n"
                          "  status                 what the daemon sees\n"
                          "  switch NAME            input to that device, or back when it has it\n"
                          "  pc                     input back to this computer\n"
                          "  learn NAME             the next key combination becomes its shortcut\n"
                          "  key NAME COMBO|none    set its shortcut, e.g. ctrl+alt+1 or mouse4\n"
                          "  enable NAME on|off     open it when plugged in, or leave it alone\n"
                          "  add SERIAL             give a plugged-in device a file\n"
                          "  forget NAME            remove a device's file\n"
                          "  rescan                 look for phones and boards\n"
                          "  reload                 read the files again\n"
                          "  autostart on|off       start the daemon at login\n"
                          "  quit                   stop the daemon\n";

} // namespace

int main(const int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0) {
        std::fputs(usage, argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    if (std::strcmp(argv[1], "--version") == 0) {
        std::puts("hid_share " HID_SHARE_VERSION);
        return 0;
    }
    std::string line;
    for (int index = 1; index < argc; ++index)
        line += (index > 1 ? " " : "") + std::string(argv[index]);
    std::string answer;
    if (!hids::control_request(line, answer)) {
        std::fputs("hid_share: the daemon is not running (start hid_share_daemon)\n", stderr);
        return 1;
    }
    std::fputs(answer.c_str(), stdout);
    if (!answer.empty() && answer.back() != '\n')
        std::fputc('\n', stdout);
    return answer.rfind("error=", 0) == 0 ? 1 : 0;
}
