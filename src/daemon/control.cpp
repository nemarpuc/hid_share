// SPDX-License-Identifier: MIT
#include "control.hpp"

#include "paths.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <vector>

namespace hids {
namespace {

constexpr size_t longest_command = 4096;

#ifndef _WIN32
// How long a connected client may take to send its line.
constexpr int client_timeout_ms = 2000;

bool socket_address(const std::string& path, sockaddr_un& address) {
    if (path.empty() || path.size() >= sizeof(address.sun_path))
        return false;
    std::memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return true;
}

// macOS has neither SOCK_CLOEXEC nor MSG_NOSIGNAL; the same two things are
// set on the descriptor instead.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

int open_socket() {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return fd;
    static_cast<void>(fcntl(fd, F_SETFD, FD_CLOEXEC));
#ifdef SO_NOSIGPIPE
    const int on = 1;
    static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on));
#endif
    return fd;
}

void write_all(const int fd, const std::string& text) {
    size_t sent = 0;
    while (sent < text.size()) {
        const ssize_t wrote = send(fd, text.data() + sent, text.size() - sent, MSG_NOSIGNAL);
        if (wrote <= 0) {
            if (wrote < 0 && errno == EINTR)
                continue;
            return;
        }
        sent += static_cast<size_t>(wrote);
    }
}
#endif

} // namespace

void ControlServer::spawn(const std::intptr_t connection) {
    const std::lock_guard<std::mutex> lock(clients_mutex_);
    for (auto each = clients_.begin(); each != clients_.end();) {
        if (each->done->load()) {
            each->thread.join();
            each = clients_.erase(each);
        } else {
            ++each;
        }
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    clients_.push_back({std::thread([this, connection, done] {
                            answer(connection);
                            done->store(true);
                        }),
                        done});
}

void ControlServer::join_clients() {
    std::vector<Client> clients;
    {
        const std::lock_guard<std::mutex> lock(clients_mutex_);
        clients.swap(clients_);
    }
    for (Client& client : clients)
        client.thread.join();
}

#ifdef _WIN32

std::string ControlServer::start(Handler handler) {
    handler_ = std::move(handler);
    std::string probe;
    if (control_request("status", probe))
        return "another hid_share_daemon is already running";
    stop_event_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    stopping_.store(false);
    thread_ = std::thread([this] { serve(); });
    return {};
}

namespace {

// How long a connected client may take to send its line or read the answer.
constexpr DWORD client_timeout_ms = 2000;

// Waits for an overlapped call to finish, at most client_timeout_ms or until
// stop is set. False (and the call cancelled) otherwise.
bool finish(const HANDLE pipe, OVERLAPPED& call, DWORD& done, const HANDLE stop) {
    const HANDLE waits[] = {call.hEvent, stop};
    if (WaitForMultipleObjects(2, waits, FALSE, client_timeout_ms) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &call);
        GetOverlappedResult(pipe, &call, &done, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &call, &done, FALSE) != 0;
}

// The daemon may run as administrator (docs/PLATFORMS.md) while the window and
// the command-line client do not. The pipe is open to this user (and SYSTEM and
// the administrators), and its Medium mandatory label lets the user's normal
// programs write to it while a sandboxed (Low) process may not; no other user
// may open it.
class PipeSecurity {
  public:
    PipeSecurity() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        user_.resize(size);
        const bool known =
            size != 0 && GetTokenInformation(token, TokenUser, user_.data(), size, &size);
        CloseHandle(token);
        if (!known)
            return;
        const PSID user = reinterpret_cast<TOKEN_USER*>(user_.data())->User.Sid;
        if (!well_known(WinLocalSystemSid, system_) ||
            !well_known(WinBuiltinAdministratorsSid, admins_) ||
            !well_known(WinMediumLabelSid, label_))
            return;
        const PSID allowed[] = {user, system_.data(), admins_.data()};
        DWORD dacl_size = static_cast<DWORD>(sizeof(ACL));
        for (const PSID sid : allowed)
            dacl_size += static_cast<DWORD>(sizeof(ACCESS_ALLOWED_ACE)) + GetLengthSid(sid);
        dacl_.resize(dacl_size);
        auto* dacl = reinterpret_cast<ACL*>(dacl_.data());
        if (!InitializeAcl(dacl, dacl_size, ACL_REVISION))
            return;
        for (const PSID sid : allowed) {
            if (!AddAccessAllowedAce(dacl, ACL_REVISION, GENERIC_ALL, sid))
                return;
        }
        const DWORD sacl_size =
            static_cast<DWORD>(sizeof(ACL) + sizeof(SYSTEM_MANDATORY_LABEL_ACE)) +
            GetLengthSid(label_.data());
        sacl_.resize(sacl_size);
        auto* sacl = reinterpret_cast<ACL*>(sacl_.data());
        if (!InitializeAcl(sacl, sacl_size, ACL_REVISION) ||
            !AddMandatoryAce(sacl, ACL_REVISION, 0, SYSTEM_MANDATORY_LABEL_NO_WRITE_UP,
                             label_.data()))
            return;
        if (!InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, dacl, FALSE) ||
            !SetSecurityDescriptorSacl(&descriptor_, TRUE, sacl, FALSE))
            return;
        attributes_.nLength = sizeof attributes_;
        attributes_.lpSecurityDescriptor = &descriptor_;
        attributes_.bInheritHandle = FALSE;
        ready_ = true;
    }
    PipeSecurity(const PipeSecurity&) = delete;
    PipeSecurity& operator=(const PipeSecurity&) = delete;
    // Null (the default descriptor: this user and administrators, same
    // integrity only) when the descriptor could not be built.
    SECURITY_ATTRIBUTES* get() { return ready_ ? &attributes_ : nullptr; }

  private:
    static bool well_known(const WELL_KNOWN_SID_TYPE type, std::vector<BYTE>& out) {
        DWORD size = SECURITY_MAX_SID_SIZE;
        out.resize(size);
        return CreateWellKnownSid(type, nullptr, out.data(), &size) != 0;
    }

    std::vector<BYTE> user_;
    std::vector<BYTE> system_;
    std::vector<BYTE> admins_;
    std::vector<BYTE> label_;
    std::vector<BYTE> dacl_;
    std::vector<BYTE> sacl_;
    SECURITY_DESCRIPTOR descriptor_{};
    SECURITY_ATTRIBUTES attributes_{};
    bool ready_{};
};

} // namespace

void ControlServer::serve() {
    const std::string name = control_endpoint();
    const HANDLE stop = static_cast<HANDLE>(stop_event_);
    PipeSecurity security;
    const HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    while (!stopping_.load()) {
        const HANDLE pipe = CreateNamedPipeA(
            name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, security.get());
        if (pipe == INVALID_HANDLE_VALUE) {
            // Never give up serving: try again shortly.
            WaitForSingleObject(stop, 1000);
            continue;
        }
        OVERLAPPED connecting{};
        connecting.hEvent = event;
        ResetEvent(event);
        bool connected =
            ConnectNamedPipe(pipe, &connecting) != 0 || GetLastError() == ERROR_PIPE_CONNECTED;
        if (!connected && GetLastError() == ERROR_IO_PENDING) {
            const HANDLE waits[] = {event, stop};
            connected = WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0;
            if (!connected) {
                CancelIoEx(pipe, &connecting);
                DWORD ignored = 0;
                GetOverlappedResult(pipe, &connecting, &ignored, TRUE);
            }
        }
        if (connected) {
            spawn(reinterpret_cast<std::intptr_t>(pipe));
            continue;
        }
        CloseHandle(pipe);
    }
    CloseHandle(event);
}

void ControlServer::answer(const std::intptr_t connection) {
    const auto pipe = reinterpret_cast<HANDLE>(connection);
    const HANDLE stop = static_cast<HANDLE>(stop_event_);
    const HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    std::string line;
    char chunk[512];
    for (;;) {
        DWORD got = 0;
        OVERLAPPED reading{};
        reading.hEvent = event;
        ResetEvent(event);
        if (!ReadFile(pipe, chunk, sizeof chunk, &got, &reading) &&
            (GetLastError() != ERROR_IO_PENDING || !finish(pipe, reading, got, stop)))
            break;
        line.append(chunk, got);
        if (got == 0 || line.find('\n') != std::string::npos || line.size() > longest_command)
            break;
    }
    const size_t end = line.find('\n');
    if (end != std::string::npos) {
        line.resize(end);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // The NUL tells the client the answer is complete: a pipe has no
        // half-close, so it cannot wait for the end of the stream.
        std::string text = handler_(line);
        text.push_back('\0');
        DWORD wrote = 0;
        OVERLAPPED writing{};
        writing.hEvent = event;
        ResetEvent(event);
        if (!WriteFile(pipe, text.data(), static_cast<DWORD>(text.size()), &wrote, &writing) &&
            GetLastError() == ERROR_IO_PENDING)
            static_cast<void>(finish(pipe, writing, wrote, stop));
        // Disconnecting before the client has read the answer would throw it
        // away; the client closes its end as soon as it has the NUL.
        DWORD ignored = 0;
        OVERLAPPED closing{};
        closing.hEvent = event;
        ResetEvent(event);
        if (!ReadFile(pipe, chunk, sizeof chunk, &ignored, &closing) &&
            GetLastError() == ERROR_IO_PENDING)
            static_cast<void>(finish(pipe, closing, ignored, stop));
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    CloseHandle(event);
}

void ControlServer::stop() {
    if (!thread_.joinable())
        return;
    stopping_.store(true);
    SetEvent(static_cast<HANDLE>(stop_event_));
    thread_.join();
    join_clients();
    CloseHandle(static_cast<HANDLE>(stop_event_));
    stop_event_ = nullptr;
}

bool control_request(const std::string& line, std::string& answer) {
    const std::string name = control_endpoint();
    if (name.empty())
        return false;
    // Every instance of the pipe may be taken by other requests (busy), and
    // just after one is taken the next is not there yet (not found): both are
    // waited out. Only a pipe that stays missing means no daemon runs.
    HANDLE pipe = INVALID_HANDLE_VALUE;
    int missing = 0;
    const ULONGLONG give_up = GetTickCount64() + 3000;
    for (;;) {
        pipe = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                           nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
            break;
        const DWORD error = GetLastError();
        if (GetTickCount64() >= give_up)
            return false;
        if (error == ERROR_PIPE_BUSY) {
            WaitNamedPipeA(name.c_str(), 250);
        } else if (error == ERROR_FILE_NOT_FOUND && ++missing < 5) {
            Sleep(10);
        } else {
            return false;
        }
    }
    const std::string message = line + "\n";
    DWORD wrote = 0;
    WriteFile(pipe, message.data(), static_cast<DWORD>(message.size()), &wrote, nullptr);
    answer.clear();
    char chunk[4096];
    DWORD got = 0;
    while (answer.find('\0') == std::string::npos &&
           ReadFile(pipe, chunk, sizeof chunk, &got, nullptr) && got != 0)
        answer.append(chunk, got);
    CloseHandle(pipe);
    const size_t end = answer.find('\0');
    if (end != std::string::npos)
        answer.resize(end);
    return true;
}

#else

std::string ControlServer::start(Handler handler) {
    handler_ = std::move(handler);
    const std::string path = control_endpoint();
    sockaddr_un address{};
    if (!socket_address(path, address))
        return "the control socket path is too long: " + path;

    std::string probe;
    if (control_request("status", probe))
        return "another hid_share_daemon is already running";
    // Nobody answered, so a file left there belongs to a daemon that died.
    unlink(path.c_str());

    listener_ = open_socket();
    if (listener_ < 0)
        return std::string("the control socket could not be created: ") + std::strerror(errno);
    // Created private from the start; bind() applies the mask.
    const mode_t previous = umask(0177);
    const int bound = bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    umask(previous);
    if (bound != 0 || listen(listener_, 8) != 0 || pipe(wake_) != 0) {
        const std::string reason = std::strerror(errno);
        close(listener_);
        listener_ = -1;
        return "the control socket could not be opened at " + path + ": " + reason;
    }
    stopping_.store(false);
    thread_ = std::thread([this] { serve(); });
    return {};
}

void ControlServer::serve() {
    while (!stopping_.load()) {
        pollfd waiting[2] = {{listener_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
        if (poll(waiting, 2, -1) < 0 || (waiting[1].revents & POLLIN) != 0)
            continue;
        const int client = accept(listener_, nullptr, nullptr);
        if (client < 0)
            continue;
        static_cast<void>(fcntl(client, F_SETFD, FD_CLOEXEC));
        spawn(client);
    }
}

void ControlServer::answer(const std::intptr_t connection) {
    const int client = static_cast<int>(connection);
    std::string line;
    char chunk[512];
    while (line.find('\n') == std::string::npos && line.size() <= longest_command) {
        pollfd reading{client, POLLIN, 0};
        if (poll(&reading, 1, client_timeout_ms) <= 0)
            break;
        const ssize_t got = recv(client, chunk, sizeof chunk, 0);
        if (got <= 0)
            break;
        line.append(chunk, static_cast<size_t>(got));
    }
    const size_t end = line.find('\n');
    if (end != std::string::npos) {
        line.resize(end);
        std::string text = handler_(line);
        text.push_back('\0');
        write_all(client, text);
    }
    close(client);
}

void ControlServer::stop() {
    if (!thread_.joinable())
        return;
    stopping_.store(true);
    const char byte = 0;
    static_cast<void>(!write(wake_[1], &byte, 1));
    thread_.join();
    join_clients();
    close(listener_);
    close(wake_[0]);
    close(wake_[1]);
    listener_ = wake_[0] = wake_[1] = -1;
    unlink(control_endpoint().c_str());
}

bool control_request(const std::string& line, std::string& answer) {
    sockaddr_un address{};
    if (!socket_address(control_endpoint(), address))
        return false;
    const int fd = open_socket();
    if (fd < 0)
        return false;
    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        close(fd);
        return false;
    }
    // A daemon that is stuck must not freeze a window that asked it. The
    // slowest command (a reload that closes every phone) takes seconds.
    timeval limit{};
    limit.tv_sec = 30;
    static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit));
    static_cast<void>(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit));
    write_all(fd, line + "\n");
    answer.clear();
    char chunk[4096];
    for (;;) {
        const ssize_t got = recv(fd, chunk, sizeof chunk, 0);
        if (got > 0) {
            answer.append(chunk, static_cast<size_t>(got));
            continue;
        }
        if (got < 0 && errno == EINTR)
            continue;
        break;
    }
    close(fd);
    const size_t end = answer.find('\0');
    if (end != std::string::npos)
        answer.resize(end);
    return true;
}

#endif

} // namespace hids
