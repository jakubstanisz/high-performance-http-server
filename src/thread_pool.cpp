// Szkielet wygenerowany z pomocą AI (Claude).
// Weryfikacja: kompilacja (-Wall -Wextra -Wpedantic) i build Debug z ASan/UBSan.
#include "nowyprojekcik/thread_pool.hpp"

#include <utility>

namespace nowy {

// TODO(Krok 2): wystartować 'threads' jthreadów, każdy woła fn_(stop_token, index).
ThreadPool::ThreadPool(std::size_t, WorkerFn fn) : fn_(std::move(fn)) {}

// Destruktor jthread sam woła request_stop() i join().
ThreadPool::~ThreadPool() = default;

void ThreadPool::request_stop() {}  // TODO(Krok 2): request_stop() na każdym jthread

}  // namespace nowy
