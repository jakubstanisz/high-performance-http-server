// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/thread_pool_test.cpp), ASan/UBSan, TSan.
#include "nowyprojekcik/thread_pool.hpp"

#include <stdexcept>
#include <utility>

namespace nowy {

ThreadPool::ThreadPool(std::size_t threads, TaskQueue& queue) : queue_(queue) {
    if (threads == 0) throw std::invalid_argument("ThreadPool: threads must be > 0");
    workers_.reserve(threads);
    for (std::size_t i = 0; i < threads; ++i) {
        workers_.emplace_back([this](std::stop_token st) {
            // pop() budzi się na stop_token i zwraca nullopt dopiero po
            // opróżnieniu kolejki, więc pętla kończy się po dokończeniu pracy.
            while (auto task = queue_.pop(st)) {
                try {
                    (*task)();
                } catch (...) {
                    // Wyjątek w zadaniu nie może zabić wątku (std::terminate).
                }
            }
        });
    }
}

ThreadPool::~ThreadPool() { stop(); }

bool ThreadPool::push_task(std::function<void()> task) {
    return queue_.push(std::move(task));
}

void ThreadPool::stop() {
    queue_.close();  // najpierw: od tej chwili push_task() zwraca false
    for (auto& w : workers_) w.request_stop();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
}

}  // namespace nowy
