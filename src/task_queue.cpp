// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/thread_pool_test.cpp), ASan/UBSan, TSan.
#include "nowyprojekcik/task_queue.hpp"

#include <utility>

namespace nowy {

bool TaskQueue::push(Task task) {
    {
        std::lock_guard lock(mu_);
        if (closed_) return false;
        tasks_.push_back(std::move(task));
    }
    cv_.notify_one();
    return true;
}

void TaskQueue::close() {
    {
        std::lock_guard lock(mu_);
        closed_ = true;
    }
    cv_.notify_all();
}

std::optional<TaskQueue::Task> TaskQueue::pop(std::stop_token st) {
    std::unique_lock lock(mu_);
    // Zwraca false tylko gdy zażądano stop, a predykat jest nadal fałszywy.
    cv_.wait(lock, st, [this] { return !tasks_.empty() || closed_; });
    if (tasks_.empty()) return std::nullopt;
    Task t = std::move(tasks_.front());
    tasks_.pop_front();
    return t;
}

}  // namespace nowy
