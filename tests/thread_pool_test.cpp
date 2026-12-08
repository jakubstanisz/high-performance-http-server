// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w buildzie Debug z ASan/UBSan oraz TSan; semantyka
// graceful shutdown (draining) sprawdzona testem z zablokowanym workerem.
#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#include "httpd/thread_pool.hpp"

TEST(ThreadPool, ZeroThreadsThrows) {
    httpd::TaskQueue q;
    EXPECT_THROW(httpd::ThreadPool(0, q), std::invalid_argument);
}

TEST(ThreadPool, RunsAllThousandTasks) {
    httpd::TaskQueue q;
    std::atomic<int> counter{0};
    {
        httpd::ThreadPool pool(4, q);
        for (int i = 0; i < 1000; ++i) {
            ASSERT_TRUE(pool.push_task([&counter] { counter.fetch_add(1); }));
        }
        pool.stop();  // graceful: dokańcza wszystko, co przyjęte
    }
    EXPECT_EQ(counter.load(), 1000);
}

TEST(ThreadPool, ManyProducers) {
    httpd::TaskQueue q;
    std::atomic<int> counter{0};
    httpd::ThreadPool pool(4, q);
    std::vector<std::thread> producers;
    for (int p = 0; p < 4; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < 1000; ++i) pool.push_task([&counter] { counter.fetch_add(1); });
        });
    }
    for (auto& t : producers) t.join();
    pool.stop();
    EXPECT_EQ(counter.load(), 4000);
}

TEST(ThreadPool, StopRejectsNewTasks) {
    httpd::TaskQueue q;
    std::atomic<int> counter{0};
    httpd::ThreadPool pool(2, q);
    pool.stop();
    EXPECT_FALSE(pool.push_task([&counter] { counter.fetch_add(1); }));
    EXPECT_EQ(counter.load(), 0);
}

TEST(ThreadPool, StopDrainsPendingTasks) {
    httpd::TaskQueue q;
    std::atomic<int> counter{0};
    std::promise<void> gate;
    std::promise<void> started;
    auto gate_f = gate.get_future().share();

    httpd::ThreadPool pool(1, q);  // jeden worker => reszta zadań czeka w kolejce
    pool.push_task([&] {
        started.set_value();
        gate_f.wait();  // trzyma jedynego workera
        counter.fetch_add(1);
    });
    started.get_future().wait();  // worker na pewno zajęty
    for (int i = 0; i < 100; ++i) pool.push_task([&counter] { counter.fetch_add(1); });

    std::thread stopper([&] { pool.stop(); });  // stop() blokuje na zajętym workerze
    // Czekamy, aż stop() zamknie kolejkę (push zaczyna zwracać false).
    while (pool.push_task([] {})) std::this_thread::yield();
    gate.set_value();  // zwalniamy workera
    stopper.join();

    EXPECT_EQ(counter.load(), 101);  // zadanie blokujące + 100 oczekujących, żadne nie zginęło
}

TEST(ThreadPool, StopIsIdempotentAndDestructorIsSafe) {
    httpd::TaskQueue q;
    httpd::ThreadPool pool(3, q);
    pool.stop();
    pool.stop();
    // destruktor woła stop() trzeci raz
}

TEST(ThreadPool, StopOnIdlePoolReturns) {
    httpd::TaskQueue q;
    httpd::ThreadPool pool(4, q);  // wszystkie wątki śpią w pop()
    pool.stop();                  // musi je obudzić (timeout ctest, gdyby się zawiesiło)
    SUCCEED();
}

TEST(ThreadPool, ThrowingTaskDoesNotKillPool) {
    httpd::TaskQueue q;
    std::atomic<int> counter{0};
    httpd::ThreadPool pool(1, q);
    pool.push_task([] { throw std::runtime_error("boom"); });
    pool.push_task([&counter] { counter.fetch_add(1); });
    pool.stop();
    EXPECT_EQ(counter.load(), 1);
}
