// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
#include "nowyprojekcik/poller.hpp"

namespace nowy {

// TODO(Krok 4): epoll_create1(EPOLL_CLOEXEC); mapowanie poll_event <-> EPOLL*.
Poller::Poller() = default;
Poller::~Poller() = default;  // TODO: close(epfd_)

bool Poller::add(int, std::uint32_t) { return false; }  // TODO: EPOLL_CTL_ADD
bool Poller::mod(int, std::uint32_t) { return false; }  // TODO: EPOLL_CTL_MOD
bool Poller::del(int) { return false; }                 // TODO: EPOLL_CTL_DEL
int Poller::wait(std::span<PollEvent>, int) { return 0; }  // TODO: epoll_wait, retry na EINTR

}  // namespace nowy
