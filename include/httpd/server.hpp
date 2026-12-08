// Napisane z pomocą AI (Claude).
// Weryfikacja: testy integracyjne (tests/server_test.cpp) na prawdziwym TCP pod
// ASan/UBSan oraz TSan.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "httpd/connection.hpp"
#include "httpd/waker.hpp"
#include "httpd/worker.hpp"

namespace httpd {

struct ServerConfig {
    std::string bind_address = "0.0.0.0";  // IPv4
    std::uint16_t port = 8080;             // 0 = port efemeryczny (odczytaj przez Server::port())
    std::size_t workers = 4;               // >= 1
    int backlog = 1024;
    ConnectionLimits connection{};
};

// Acceptor + N workerów (round-robin). Wątek wołający run() jest acceptorem
// i ma własny Poller; każdy Worker ma własny Poller, Waker i mapę połączeń.
//
// Typowe użycie:
//     Server server(cfg, handler);
//     server.bind();                 // port() jest już znany
//     std::thread t([&]{ server.run(); });
//     ...
//     server.stop();                 // blokuje do pełnego zamknięcia
//     t.join();
class Server {
public:
    using Handler = Connection::Handler;

    // Handler domyślny: 200 OK, "Hello, World!". Podmień na własny (routing: lambda
    // oglądająca Request::method/path i wypełniająca Response).
    static void hello_handler(const Request& req, Response& resp);

    explicit Server(ServerConfig cfg, Handler handler = hello_handler);
    ~Server();  // stop()
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // socket + SO_REUSEADDR + bind + listen + O_NONBLOCK. Idempotentne. Rzuca
    // std::system_error (np. port zajęty). Na Linuksie ustawia SIGPIPE na SIG_IGN.
    void bind();

    // Port, na którym serwer słucha (po bind()). Przydatne przy cfg.port == 0.
    std::uint16_t port() const noexcept { return port_.load(); }

    // Blokuje (jako acceptor) do stop()/request_stop(). Woła bind(), jeśli trzeba,
    // startuje workery, a po zakończeniu pętli sam zamyka listener i dołącza workery.
    // Jednorazowe: po zatrzymaniu serwera nie da się go uruchomić ponownie.
    void run();

    // Tylko sygnał zatrzymania: nie blokuje, bezpieczne z handlera sygnału (atomic + write).
    void request_stop() noexcept;

    // request_stop() i czekanie na pełne zamknięcie (listener zamknięty, workery
    // dołączone). Idempotentne, wątkowo bezpieczne. NIE wołać z handlera zapytania
    // ani z wątku, który wykonuje run() (zakleszczenie).
    void stop();

private:
    enum class State { Idle, Running, Stopped };

    void open_listener();
    void accept_loop();
    void accept_ready();
    void teardown();
    void close_listener();

    ServerConfig cfg_;
    Handler handler_;  // stabilny adres: Workery i Connection trzymają referencję

    std::atomic<std::uint16_t> port_{0};
    int listen_fd_ = -1;  // chroniony mu_ poza pętlą acceptora
    Waker acceptor_waker_;
    std::atomic<bool> stopping_{false};

    std::vector<std::unique_ptr<Worker>> workers_;
    std::size_t next_worker_ = 0;  // tylko wątek acceptora

    std::mutex mu_;
    std::condition_variable cv_;
    State state_ = State::Idle;
};

}  // namespace httpd
