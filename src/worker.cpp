// Napisane z pomocą AI (Claude).
// Weryfikacja: testy integracyjne (tests/server_test.cpp) na prawdziwym TCP pod
// ASan/UBSan oraz TSan.
#include "httpd/worker.hpp"

#include <unistd.h>

#include <array>
#include <cerrno>
#include <system_error>
#include <utility>

namespace httpd {

Worker::Worker(const Connection::Handler& handler, ConnectionLimits limits)
    : handler_(handler), limits_(limits) {
    if (!poller_.add(waker_.get_fd(), poll_event::kReadable)) {
        throw std::system_error(errno, std::generic_category(), "Worker: register waker");
    }
}

Worker::~Worker() {
    request_stop();
    join();
}

void Worker::start() {
    thread_ = std::jthread([this](std::stop_token st) { loop(st); });
}

void Worker::submit(int fd) {
    {
        std::lock_guard lock(mu_);
        if (accepting_) {
            pending_.push_back(fd);
            waker_.wake();
            return;
        }
    }
    ::close(fd);  // Worker już się zatrzymał: nie zostawiamy wycieku deskryptora
}

void Worker::request_stop() {
    thread_.request_stop();
    waker_.wake();  // budzi poller_.wait; bez tego czekalibyśmy do końca ticka
}

void Worker::join() {
    if (thread_.joinable()) thread_.join();
}

void Worker::loop(std::stop_token st) {
    std::array<PollEvent, 256> events;
    while (!st.stop_requested()) {
        const int n = poller_.wait(events, kTickMs);
        if (n < 0) break;  // nieoczekiwany błąd epoll: nie ma jak działać dalej
        for (int i = 0; i < n; ++i) {
            const PollEvent& ev = events[static_cast<std::size_t>(i)];
            if (ev.fd == waker_.get_fd()) {
                waker_.drain();
                adopt_pending();
            } else {
                handle_event(ev);
            }
        }
    }
    shutdown();
}

void Worker::adopt_pending() {
    std::vector<int> fds;
    {
        std::lock_guard lock(mu_);
        fds.swap(pending_);
    }
    for (const int fd : fds) {
        std::unique_ptr<Connection> conn;
        try {
            conn = std::make_unique<Connection>(fd, handler_, limits_);
        } catch (...) {
            ::close(fd);  // Connection nie przejęła fd
            continue;
        }
        if (!poller_.add(fd, conn->interest())) continue;  // ~Connection zamyka fd
        conns_.emplace(fd, std::move(conn));
        connections_.store(conns_.size(), std::memory_order_relaxed);
    }
}

void Worker::handle_event(const PollEvent& ev) {
    const auto it = conns_.find(ev.fd);
    if (it == conns_.end()) return;  // zdarzenie dla już zamkniętego połączenia
    Connection& conn = *it->second;

    // Zarejestrowana maska == interest() sprzed wywołania (niezmiennik tej pętli),
    // więc nie trzeba jej przechowywać osobno.
    const std::uint32_t before = conn.interest();

    Outcome out = Outcome::Open;
    if (ev.events & poll_event::kError) {
        out = Outcome::Closed;
    } else {
        // Najpierw dane: peer mógł wysłać żądanie i od razu zamknąć (HUP razem z IN).
        if (ev.events & poll_event::kReadable) out = conn.on_readable();
        if (out == Outcome::Open && (ev.events & poll_event::kWritable)) out = conn.on_writable();
        if (out == Outcome::Open && (ev.events & poll_event::kHangup) &&
            !(ev.events & (poll_event::kReadable | poll_event::kWritable))) {
            out = Outcome::Closed;
        }
    }

    if (out == Outcome::Closed) {
        close_connection(it);
        return;
    }
    if (conn.interest() != before && !poller_.mod(ev.fd, conn.interest())) {
        close_connection(it);
    }
}

void Worker::close_connection(std::unordered_map<int, std::unique_ptr<Connection>>::iterator it) {
    poller_.del(it->first);  // fd jest jeszcze otwarty (zamknie go destruktor Connection)
    conns_.erase(it);
    connections_.store(conns_.size(), std::memory_order_relaxed);
}

void Worker::shutdown() {
    std::vector<int> leftovers;
    {
        std::lock_guard lock(mu_);
        accepting_ = false;  // od tej chwili submit() zamyka fd samodzielnie
        leftovers.swap(pending_);
    }
    for (const int fd : leftovers) ::close(fd);
    // Zamknięcie połączeń: odpowiedzi w locie są porzucane (brak "drain" przy stop).
    conns_.clear();
    connections_.store(0, std::memory_order_relaxed);
}

}  // namespace httpd
