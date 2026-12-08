// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/thread_pool_test.cpp), build Debug
// z ASan/UBSan oraz TSan.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>

namespace httpd {

// Kolejka zadań współdzielona przez producentów i wątki ThreadPool.
class TaskQueue {
public:
    using Task = std::function<void()>;

    // false, jeśli kolejka jest zamknięta (zadanie NIE zostało przyjęte).
    bool push(Task task);

    // Od teraz push() zwraca false. Zadania już w kolejce zostają do wykonania.
    // Idempotentne.
    void close();

    // Blokuje do pojawienia się zadania. Zwraca std::nullopt dopiero, gdy kolejka
    // jest pusta ORAZ (zamknięta albo zażądano stop). Dzięki temu zadania przyjęte
    // przed zamknięciem nigdy nie giną (graceful shutdown).
    std::optional<Task> pop(std::stop_token st);

private:
    std::mutex mu_;
    std::condition_variable_any cv_;  // _any: wait z std::stop_token
    std::deque<Task> tasks_;
    bool closed_ = false;
};

}  // namespace httpd
