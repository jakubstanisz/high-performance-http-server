// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w buildzie Debug z ASan/UBSan oraz TSan (epoll-shim na macOS).
#include <gtest/gtest.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <thread>

#include "httpd/poller.hpp"
#include "httpd/waker.hpp"

namespace {

using httpd::PollEvent;
using httpd::Poller;
namespace pe = httpd::poll_event;

struct Pipe {
    int r = -1, w = -1;
    Pipe() {
        int fds[2];
        EXPECT_EQ(::pipe(fds), 0);
        r = fds[0];
        w = fds[1];
        ::fcntl(r, F_SETFL, ::fcntl(r, F_GETFL) | O_NONBLOCK);
    }
    ~Pipe() { ::close(r); ::close(w); }
};

struct SocketPair {
    int a = -1, b = -1;
    SocketPair() {
        int sv[2];
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
        a = sv[0];
        b = sv[1];
        ::fcntl(a, F_SETFL, ::fcntl(a, F_GETFL) | O_NONBLOCK);
    }
    ~SocketPair() { if (a >= 0) ::close(a); if (b >= 0) ::close(b); }
};

}  // namespace

TEST(Poller, ReportsReadableOnlyWhenDataArrives) {
    Poller p;
    Pipe pipe;
    ASSERT_TRUE(p.add(pipe.r, pe::kReadable));
    std::array<PollEvent, 8> ev;
    EXPECT_EQ(p.wait(ev, 0), 0);
    ASSERT_EQ(::write(pipe.w, "x", 1), 1);
    ASSERT_EQ(p.wait(ev, 1000), 1);
    EXPECT_EQ(ev[0].fd, pipe.r);
    EXPECT_TRUE(ev[0].events & pe::kReadable);
}

TEST(Poller, LevelTriggeredKeepsReportingUntilDrained) {
    Poller p;
    Pipe pipe;
    ASSERT_TRUE(p.add(pipe.r, pe::kReadable));
    ASSERT_EQ(::write(pipe.w, "ab", 2), 2);
    std::array<PollEvent, 8> ev;
    EXPECT_EQ(p.wait(ev, 100), 1);
    char c;
    ASSERT_EQ(::read(pipe.r, &c, 1), 1);  // odczyt połowy
    EXPECT_EQ(p.wait(ev, 100), 1);        // nadal gotowe
    ASSERT_EQ(::read(pipe.r, &c, 1), 1);
    EXPECT_EQ(p.wait(ev, 0), 0);
}

TEST(Poller, ReportsWritable) {
    Poller p;
    SocketPair sp;
    ASSERT_TRUE(p.add(sp.a, pe::kWritable));
    std::array<PollEvent, 4> ev;
    ASSERT_EQ(p.wait(ev, 100), 1);
    EXPECT_TRUE(ev[0].events & pe::kWritable);
}

TEST(Poller, ModChangesInterest) {
    Poller p;
    SocketPair sp;
    std::array<PollEvent, 4> ev;
    ASSERT_TRUE(p.add(sp.a, pe::kReadable));
    EXPECT_EQ(p.wait(ev, 20), 0);  // pusty socket: nie jest czytelny
    ASSERT_TRUE(p.mod(sp.a, pe::kWritable));
    ASSERT_EQ(p.wait(ev, 100), 1);
    EXPECT_TRUE(ev[0].events & pe::kWritable);
    EXPECT_FALSE(ev[0].events & pe::kReadable);
}

TEST(Poller, DelStopsEvents) {
    Poller p;
    Pipe pipe;
    ASSERT_TRUE(p.add(pipe.r, pe::kReadable));
    ASSERT_TRUE(p.del(pipe.r));
    ASSERT_EQ(::write(pipe.w, "x", 1), 1);
    std::array<PollEvent, 4> ev;
    EXPECT_EQ(p.wait(ev, 30), 0);
}

TEST(Poller, ErrorsAreReportedViaReturnValueAndErrno) {
    Poller p;
    Pipe pipe;
    ASSERT_TRUE(p.add(pipe.r, pe::kReadable));
    EXPECT_FALSE(p.add(pipe.r, pe::kReadable));
    EXPECT_EQ(errno, EEXIST);
    EXPECT_FALSE(p.del(pipe.w));  // nigdy niedodany
    EXPECT_EQ(errno, ENOENT);
    EXPECT_FALSE(p.mod(pipe.w, pe::kReadable));
    EXPECT_EQ(errno, ENOENT);
    EXPECT_FALSE(p.add(-1, pe::kReadable));
}

TEST(Poller, PeerCloseShowsUpAsReadableEof) {
    Poller p;
    SocketPair sp;
    ASSERT_TRUE(p.add(sp.a, pe::kReadable));
    ::close(sp.b);
    sp.b = -1;
    std::array<PollEvent, 4> ev;
    ASSERT_EQ(p.wait(ev, 200), 1);
    EXPECT_TRUE(ev[0].events & pe::kReadable);  // żeby read() zobaczył 0
    char c;
    EXPECT_EQ(::read(sp.a, &c, 1), 0);
}

TEST(Poller, WaitTimesOutAfterRoughlyTheRequestedTime) {
    Poller p;
    Pipe pipe;
    ASSERT_TRUE(p.add(pipe.r, pe::kReadable));
    std::array<PollEvent, 4> ev;
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(p.wait(ev, 60), 0);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_GE(ms, 50);
    EXPECT_LT(ms, 1000);
}

TEST(Poller, OutputSpanLimitsBatchAndRestIsReportedNextTime) {
    Poller p;
    Pipe a, b, c;
    for (auto* pp : {&a, &b, &c}) {
        ASSERT_TRUE(p.add(pp->r, pe::kReadable));
        ASSERT_EQ(::write(pp->w, "x", 1), 1);
    }
    std::array<PollEvent, 2> ev;
    EXPECT_EQ(p.wait(ev, 100), 2);  // tylko tyle, ile mieści span
    // Level-triggered: nieodebrane nadal gotowe, więc kolejne wait nie gubi niczego.
    std::array<PollEvent, 8> all;
    EXPECT_EQ(p.wait(all, 100), 3);
    EXPECT_EQ(p.wait(std::span<PollEvent>{}, 0), 0);  // pusty span
}

TEST(Poller, WakerWakesBlockedWaitFromAnotherThread) {
    Poller p;
    httpd::Waker w;
    ASSERT_TRUE(p.add(w.get_fd(), pe::kReadable));
    std::thread t([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        w.wake();
    });
    std::array<PollEvent, 4> ev;
    const auto t0 = std::chrono::steady_clock::now();
    const int n = p.wait(ev, 5000);  // bez wake() czekałoby 5 s
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    t.join();
    ASSERT_EQ(n, 1);
    EXPECT_EQ(ev[0].fd, w.get_fd());
    EXPECT_LT(ms, 2000);
    w.drain();
    EXPECT_EQ(p.wait(ev, 0), 0);  // po drain() poller level-triggered już nie zgłasza
}
