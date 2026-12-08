// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w buildzie Debug z ASan/UBSan; kolejność sprawdzeń
// przejrzona ręcznie (poll() zamiast Pollera, bo Poller jeszcze nie istnieje).
#include <gtest/gtest.h>
#include <fcntl.h>
#include <poll.h>

#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "nowyprojekcik/waker.hpp"

namespace {

// Czeka na gotowość do odczytu; zwraca poll(): 1 = gotowe, 0 = timeout.
int poll_readable(int fd, int timeout_ms) {
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, timeout_ms);
}

}  // namespace

TEST(Waker, FdIsNonBlockingAndCloexec) {
    nowy::Waker w;
    EXPECT_TRUE(::fcntl(w.get_fd(), F_GETFL) & O_NONBLOCK);
    EXPECT_TRUE(::fcntl(w.get_fd(), F_GETFD) & FD_CLOEXEC);
}

TEST(Waker, NotReadableUntilWoken) {
    nowy::Waker w;
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 0);
    w.wake();
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 1);
}

TEST(Waker, DrainClearsReadiness) {
    nowy::Waker w;
    for (int i = 0; i < 10; ++i) w.wake();  // wiele wybudzeń zlewa się w jedno
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 1);
    w.drain();
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 0);
}

TEST(Waker, WakeFromAnotherThreadReachesWaiter) {
    nowy::Waker w;
    std::promise<bool> got;
    auto fut = got.get_future();

    std::thread waiter([&] {
        const int r = poll_readable(w.get_fd(), 5000);
        if (r == 1) w.drain();
        got.set_value(r == 1);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // waiter śpi w poll()
    w.wake();

    ASSERT_EQ(fut.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_TRUE(fut.get());
    waiter.join();
}

TEST(Waker, WakeNeverBlocksWhenPipeIsFull) {
    nowy::Waker w;
    // Pojemność pipe'a to kilkadziesiąt KB; 1 mln zapisów na pewno ją przekracza.
    // Gdyby wake() blokował na pełnym pipe, test zawiesiłby się (timeout ctest).
    for (int i = 0; i < 1'000'000; ++i) w.wake();
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 1);
    w.drain();
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 0);
}

TEST(Waker, ConcurrentWakesAreSafe) {
    nowy::Waker w;
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t) {
        ts.emplace_back([&] { for (int i = 0; i < 10'000; ++i) w.wake(); });
    }
    for (auto& t : ts) t.join();
    EXPECT_EQ(poll_readable(w.get_fd(), 0), 1);
}
