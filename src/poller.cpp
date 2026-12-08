// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/poller_test.cpp), build Debug z ASan/UBSan oraz TSan.
#include "httpd/poller.hpp"

#include <sys/epoll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>

namespace httpd {

namespace {

// Tryb level-triggered celowo (patrz docs/poller_spike.md): bez EPOLLET.
std::uint32_t to_epoll(std::uint32_t interest) {
    std::uint32_t ev = 0;
    if (interest & poll_event::kReadable) ev |= EPOLLIN;
    if (interest & poll_event::kWritable) ev |= EPOLLOUT;
    return ev;  // EPOLLERR i EPOLLHUP kernel zgłasza zawsze
}

std::uint32_t from_epoll(std::uint32_t ev) {
    std::uint32_t out = 0;
    if (ev & EPOLLIN) out |= poll_event::kReadable;
    if (ev & EPOLLOUT) out |= poll_event::kWritable;
    if (ev & EPOLLERR) out |= poll_event::kError;
    if (ev & EPOLLHUP) out |= poll_event::kHangup;
    return out;
}

// Górny limit zdarzeń na jedno wywołanie; tablica na stosie, bez alokacji w hot path.
constexpr std::size_t kMaxBatch = 1024;

}  // namespace

Poller::Poller() : epfd_(::epoll_create1(EPOLL_CLOEXEC)) {
    if (epfd_ < 0) throw std::system_error(errno, std::generic_category(), "epoll_create1");
}

Poller::~Poller() {
    if (epfd_ >= 0) ::close(epfd_);
}

bool Poller::add(int fd, std::uint32_t interest) {
    epoll_event ev{};
    ev.events = to_epoll(interest);
    ev.data.fd = fd;
    return ::epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &ev) == 0;
}

bool Poller::mod(int fd, std::uint32_t interest) {
    epoll_event ev{};
    ev.events = to_epoll(interest);
    ev.data.fd = fd;
    return ::epoll_ctl(epfd_, EPOLL_CTL_MOD, fd, &ev) == 0;
}

bool Poller::del(int fd) {
    epoll_event ev{};  // stare jądra wymagają niepustego wskaźnika
    return ::epoll_ctl(epfd_, EPOLL_CTL_DEL, fd, &ev) == 0;
}

int Poller::wait(std::span<PollEvent> out, int timeout_ms) {
    if (out.empty()) return 0;
    std::array<epoll_event, kMaxBatch> raw;
    const int max = static_cast<int>(std::min(out.size(), kMaxBatch));
    const int n = ::epoll_wait(epfd_, raw.data(), max, timeout_ms);
    if (n < 0) return errno == EINTR ? 0 : -1;
    for (int i = 0; i < n; ++i) {
        out[static_cast<std::size_t>(i)] = PollEvent{raw[static_cast<std::size_t>(i)].data.fd,
                                                     from_epoll(raw[static_cast<std::size_t>(i)].events)};
    }
    return n;
}

}  // namespace httpd
