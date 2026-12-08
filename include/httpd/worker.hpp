// Napisane z pomocą AI (Claude).
// Weryfikacja: testy integracyjne (tests/server_test.cpp) na prawdziwym TCP pod
// ASan/UBSan oraz TSan.
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <vector>

#include "httpd/connection.hpp"
#include "httpd/poller.hpp"
#include "httpd/waker.hpp"

namespace httpd {

// Jeden wątek roboczy: własny Poller, własny Waker i mapa połączeń, które do niego
// należą (tylko ten wątek ich dotyka, więc połączenia nie potrzebują mutexów).
// Z zewnątrz bezpieczne wątkowo są wyłącznie submit(), request_stop() i connection_count().
class Worker {
public:
    // `handler` musi przeżyć Workera (należy do Servera).
    Worker(const Connection::Handler& handler, ConnectionLimits limits);
    ~Worker();  // request_stop() + join()
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;

    void start();

    // Przekazuje WŁASNOŚĆ nad fd (zawsze: po submit() fd należy do Workera, także gdy ten
    // już się zatrzymał - wtedy zostanie zamknięty). Kolejka + Waker::wake().
    void submit(int fd);

    void request_stop();  // stop_token + wake; nie blokuje
    void join();

    std::size_t connection_count() const noexcept { return connections_.load(std::memory_order_relaxed); }

private:
    void loop(std::stop_token st);
    void adopt_pending();
    void handle_event(const PollEvent& ev);
    void close_connection(std::unordered_map<int, std::unique_ptr<Connection>>::iterator it);
    void shutdown();

    // Tick pollera. Dziś tylko siatka bezpieczeństwa (zatrzymanie idzie przez Waker);
    // później: krok timing wheel.
    static constexpr int kTickMs = 1000;

    const Connection::Handler& handler_;
    ConnectionLimits limits_;

    Poller poller_;
    Waker waker_;

    std::mutex mu_;
    std::vector<int> pending_;  // chroniony mu_
    bool accepting_ = true;     // chroniony mu_; false po zakończeniu pętli

    std::unordered_map<int, std::unique_ptr<Connection>> conns_;  // tylko wątek workera
    std::atomic<std::size_t> connections_{0};

    std::jthread thread_;
};

}  // namespace httpd
