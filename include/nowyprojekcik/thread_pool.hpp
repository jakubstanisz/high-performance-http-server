// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja i build Debug z ASan/UBSan.
#pragma once

#include <cstddef>
#include <functional>
#include <stop_token>
#include <thread>
#include <vector>

namespace nowy {

// N wątków roboczych (std::jthread). Każdy wykonuje przekazaną funkcję z własnym
// stop_token i indeksem. Graceful shutdown: request_stop(), potem join w destruktorze.
class ThreadPool {
public:
    using WorkerFn = std::function<void(std::stop_token, std::size_t index)>;

    ThreadPool(std::size_t threads, WorkerFn fn);
    ~ThreadPool();
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void request_stop();
    std::size_t size() const noexcept { return workers_.size(); }

private:
    WorkerFn fn_;
    std::vector<std::jthread> workers_;
};

}  // namespace nowy
