// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/thread_pool_test.cpp), build Debug
// z ASan/UBSan oraz TSan.
#pragma once

#include <cstddef>
#include <functional>
#include <thread>
#include <vector>

#include "nowyprojekcik/task_queue.hpp"

namespace nowy {

// N wątków (std::jthread) pobierających zadania z kolejki przekazanej z zewnątrz.
// Kolejka musi żyć dłużej niż pula.
//
// Graceful shutdown (stop()): kolejka przestaje przyjmować zadania, wątki kończą
// WSZYSTKIE zadania już przyjęte, po czym są dołączane. Żadne przyjęte zadanie
// nie ginie. Zadanie, które rzuci wyjątek, jest połykane (wątek żyje dalej).
class ThreadPool {
public:
    ThreadPool(std::size_t threads, TaskQueue& queue);  // threads == 0 => std::invalid_argument
    ~ThreadPool();                                      // woła stop()
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // false po stop(): zadanie nie zostało przyjęte i nie zostanie wykonane.
    bool push_task(std::function<void()> task);

    // Idempotentne. Blokuje do zakończenia pracy wszystkich wątków.
    // Nie wołać z zadania wykonywanego przez tę pulę (self-join).
    void stop();

    std::size_t size() const noexcept { return workers_.size(); }

private:
    TaskQueue& queue_;
    std::vector<std::jthread> workers_;
};

}  // namespace nowy
