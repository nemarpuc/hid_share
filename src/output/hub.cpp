// SPDX-License-Identifier: MIT
#include "hub.hpp"

#include <algorithm>
#include <limits>

#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace hids {
namespace {

int32_t narrow(const int64_t value) noexcept {
    return static_cast<int32_t>(std::clamp<int64_t>(value, std::numeric_limits<int32_t>::min(),
                                                    std::numeric_limits<int32_t>::max()));
}

// The sender sleeps on a condition variable: a timer slack of one nanosecond
// keeps its wake-ups from being rounded up, and a real-time priority, where the
// user is allowed one, keeps a busy game from running in front of it.
void favour_this_thread() noexcept {
#ifdef __linux__
    static_cast<void>(prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL));
    sched_param parameter{};
    parameter.sched_priority = 20;
    static_cast<void>(pthread_setschedparam(pthread_self(), SCHED_RR, &parameter));
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#endif
}

} // namespace

Hub::Hub() {
    for (int link = 0; link < max_links; ++link)
        links_[static_cast<size_t>(link)].sink.bind(this, link);
    backends_.push_back(make_aoa_backend());
    backends_.push_back(make_mim_backend());
    found_counts_.assign(backends_.size(), 0);
}

Hub::~Hub() { stop(); }

std::string Hub::start() {
    start_errors_.assign(backends_.size(), {});
    std::string errors;
    size_t started = 0;
    for (size_t each = 0; each < backends_.size(); ++each) {
        start_errors_[each] = backends_[each]->start();
        if (start_errors_[each].empty())
            ++started;
        else
            errors += (errors.empty() ? "" : "; ") + start_errors_[each];
    }
    return started == 0 ? errors : std::string();
}

void Hub::stop() {
    for (Link& link : links_) {
        if (!link.sender.joinable())
            continue;
        {
            const std::lock_guard<std::mutex> lock(link.queue);
            link.stopping = true;
        }
        link.wake.notify_one();
        link.sender.join();
    }
    for (Link& link : links_) {
        const std::lock_guard<std::mutex> lock(link.port_lock);
        close_locked(link);
    }
    const std::lock_guard<std::mutex> lock(scan_lock_);
    for (const std::unique_ptr<Backend>& backend : backends_)
        backend->stop();
    found_.clear();
    found_counts_.assign(backends_.size(), 0);
}

std::vector<TargetInfo> Hub::scan(const ScanRequest& request, std::string& error) {
    const std::lock_guard<std::mutex> lock(scan_lock_);
    found_.clear();
    found_counts_.assign(backends_.size(), 0);
    for (size_t each = 0; each < backends_.size(); ++each) {
        const std::string prefix = std::string(backends_[each]->name()) + ": ";
        if (each < start_errors_.size() && !start_errors_[each].empty()) {
            error += (error.empty() ? "" : "; ") + prefix + start_errors_[each];
            continue;
        }
        std::string note;
        std::vector<TargetInfo> part = backends_[each]->scan(request, note);
        if (!note.empty())
            error += (error.empty() ? "" : "; ") + prefix + note;
        found_counts_[each] = part.size();
        for (TargetInfo& target : part)
            found_.push_back(std::move(target));
    }
    return found_;
}

int Hub::open(const size_t index, const MimDevice& mim, std::string& error) {
    const std::lock_guard<std::mutex> scanning(scan_lock_);
    Backend* backend = nullptr;
    size_t local = index;
    for (size_t each = 0; each < backends_.size() && backend == nullptr; ++each) {
        if (local < found_counts_[each])
            backend = backends_[each].get();
        else
            local -= found_counts_[each];
    }
    if (backend == nullptr || index >= found_.size()) {
        error = "the target is not in the last scan";
        return -1;
    }
    const std::string serial = found_[index].serial;

    // A target goes back to the slot it had, then to a slot that has had none:
    // a phone's Context hands out HID ids once, and Android tears old ones down slowly.
    int slot = -1;
    {
        const std::lock_guard<std::mutex> lock(slots_);
        const auto pick = [&](const auto& wanted) {
            for (int link = 0; link < max_links && slot < 0; ++link) {
                const Link& entry = links_[static_cast<size_t>(link)];
                if (!entry.taken && wanted(entry))
                    slot = link;
            }
        };
        pick([&](const Link& entry) { return !serial.empty() && entry.last_serial == serial; });
        pick([](const Link& entry) { return entry.last_serial.empty(); });
        pick([](const Link&) { return true; });
        if (slot >= 0)
            links_[static_cast<size_t>(slot)].taken = true;
    }
    if (slot < 0) {
        error = "too many targets are open";
        return -1;
    }
    Link& link = links_[static_cast<size_t>(slot)];
    {
        const std::lock_guard<std::mutex> lock(link.port_lock);
        std::unique_ptr<Port> port = backend->open(local, slot, mim, error);
        if (port == nullptr) {
            const std::lock_guard<std::mutex> free(slots_);
            link.taken = false;
            return -1;
        }
        link.port = std::move(port);
    }
    {
        const std::lock_guard<std::mutex> lock(link.queue);
        link.dx = link.dy = link.wheel = link.pan = 0;
        link.head = link.count = 0;
        link.stopping = false;
    }
    {
        const std::lock_guard<std::mutex> lock(link.note);
        link.failure.clear();
    }
    link.failed.store(false, std::memory_order_relaxed);
    link.last_serial = serial;
    if (!link.sender.joinable())
        link.sender = std::thread([this, &link] { run(link); });
    link.open.store(true, std::memory_order_release);
    return slot;
}

void Hub::close_locked(Link& link) {
    link.open.store(false, std::memory_order_release);
    if (link.port != nullptr)
        link.port->close();
    link.port.reset();
}

void Hub::close(const int link) {
    if (link < 0 || link >= max_links)
        return;
    Link& entry = links_[static_cast<size_t>(link)];
    {
        const std::lock_guard<std::mutex> lock(entry.port_lock);
        close_locked(entry);
    }
    const std::lock_guard<std::mutex> lock(slots_);
    entry.taken = false;
}

void Hub::check(const int link) {
    if (link < 0 || link >= max_links)
        return;
    Link& entry = links_[static_cast<size_t>(link)];
    std::unique_lock<std::mutex> lock(entry.port_lock, std::try_to_lock);
    if (!lock.owns_lock() || !entry.open.load(std::memory_order_acquire) || entry.port == nullptr)
        return;
    if (!entry.port->healthy())
        fail(entry, entry.port->error());
}

bool Hub::alive(const int link) const noexcept {
    if (link < 0 || link >= max_links)
        return false;
    const Link& entry = links_[static_cast<size_t>(link)];
    return entry.open.load(std::memory_order_acquire) &&
           !entry.failed.load(std::memory_order_acquire);
}

std::string Hub::failure(const int link) const {
    if (link < 0 || link >= max_links)
        return {};
    const Link& entry = links_[static_cast<size_t>(link)];
    const std::lock_guard<std::mutex> lock(entry.note);
    return entry.failure;
}

Sink& Hub::sink(const int link) noexcept {
    return links_[static_cast<size_t>(std::clamp(link, 0, max_links - 1))].sink;
}

int Hub::start_proxy(const int link, const uint16_t port, bool& held, bool& absent) {
    held = absent = false;
    if (link < 0 || link >= max_links)
        return proxy_refused;
    Link& entry = links_[static_cast<size_t>(link)];
    const std::lock_guard<std::mutex> lock(entry.port_lock);
    if (entry.port == nullptr)
        return proxy_refused;
    return entry.port->start_proxy(port, held, absent);
}

void Hub::LinkSink::move(const int32_t dx, const int32_t dy) {
    Link& link = hub_->links_[link_];
    {
        const std::lock_guard<std::mutex> lock(link.queue);
        link.dx += dx;
        link.dy += dy;
    }
    link.wake.notify_one();
}

void Hub::LinkSink::scroll(const int32_t wheel, const int32_t pan) {
    Link& link = hub_->links_[link_];
    {
        const std::lock_guard<std::mutex> lock(link.queue);
        link.wheel += wheel;
        link.pan += pan;
    }
    link.wake.notify_one();
}

void Hub::LinkSink::button(const unsigned button, const bool down) {
    hub_->push(hub_->links_[link_], {event_button, static_cast<uint16_t>(button), down});
}

void Hub::LinkSink::key(const uint16_t usage, const bool down) {
    hub_->push(hub_->links_[link_], {event_key, usage, down});
}

void Hub::LinkSink::media(const uint16_t usage, const bool down) {
    hub_->push(hub_->links_[link_], {event_media, usage, down});
}

void Hub::push(Link& link, const Event& event) {
    {
        const std::lock_guard<std::mutex> lock(link.queue);
        // A full queue means the target stopped answering; the link fails on its
        // own timeout, so the newest edge is dropped here.
        if (link.count == link.events.size())
            return;
        link.events[(link.head + link.count) % link.events.size()] = event;
        ++link.count;
    }
    link.wake.notify_one();
}

void Hub::run(Link& link) {
    favour_this_thread();
    std::unique_lock<std::mutex> lock(link.queue);
    for (;;) {
        link.wake.wait(lock, [&] {
            return link.stopping || link.count != 0 || link.dx != 0 || link.dy != 0 ||
                   link.wheel != 0 || link.pan != 0;
        });
        if (link.stopping)
            return;
        // A report holds one state per key and button, so a second edge of the
        // same one waits for the next report.
        std::array<Event, 32> batch{};
        size_t taken = 0;
        while (link.count != 0 && taken < batch.size()) {
            const Event& front = link.events[link.head];
            const bool repeat =
                std::any_of(batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(taken),
                            [&](const Event& earlier) {
                                return earlier.kind == front.kind &&
                                       (earlier.code == front.code || front.kind == event_media);
                            });
            if (repeat)
                break;
            batch[taken++] = front;
            link.head = (link.head + 1) % link.events.size();
            --link.count;
        }
        const int64_t motion[4] = {link.dx, link.dy, link.wheel, link.pan};
        link.dx = link.dy = link.wheel = link.pan = 0;
        lock.unlock();
        deliver(link, motion, batch.data(), taken);
        lock.lock();
    }
}

void Hub::deliver(Link& link, const int64_t (&motion)[4], const Event* events, const size_t count) {
    const std::lock_guard<std::mutex> lock(link.port_lock);
    if (!link.open.load(std::memory_order_acquire) || link.failed.load(std::memory_order_acquire) ||
        link.port == nullptr)
        return;
    Port& port = *link.port;
    uint8_t touched = 0;
    bool ok = true;
    if (motion[0] != 0 || motion[1] != 0) {
        ok = port.mouse_move(narrow(motion[0]), narrow(motion[1]));
        touched |= node_bit(node_mouse);
    }
    if (ok && (motion[2] != 0 || motion[3] != 0)) {
        ok = port.mouse_scroll(narrow(motion[2]), narrow(motion[3]));
        touched |= node_bit(node_mouse);
    }
    for (size_t index = 0; index < count && ok; ++index) {
        const Event& event = events[index];
        switch (event.kind) {
        case event_button:
            ok = port.button(event.code, event.down);
            touched |= node_bit(node_mouse);
            break;
        case event_key:
            ok = port.key(event.code, event.down);
            touched |= node_bit(node_keyboard);
            break;
        case event_media:
            ok = port.media(event.code, event.down);
            touched |= node_bit(node_media);
            break;
        default:
            break;
        }
    }
    if (ok && touched != 0)
        ok = port.flush(touched);
    if (!ok)
        fail(link, port.error());
}

void Hub::fail(Link& link, const std::string& why) {
    {
        const std::lock_guard<std::mutex> lock(link.note);
        link.failure = why;
    }
    link.failed.store(true, std::memory_order_release);
}

} // namespace hids
