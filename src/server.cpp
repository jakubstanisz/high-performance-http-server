// Napisane z pomocą AI (Claude).
// Weryfikacja: testy integracyjne (tests/server_test.cpp) na prawdziwym TCP pod
// ASan/UBSan oraz TSan.
#include "httpd/server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#include "httpd/poller.hpp"

namespace httpd {

namespace {

// Tick pętli acceptora: siatka bezpieczeństwa, zatrzymanie idzie przez Waker.
constexpr int kTickMs = 1000;
// Górny limit accept() na jedno zdarzenie (sprawiedliwość wobec Wakera i błędów).
constexpr int kMaxAcceptsPerEvent = 128;

[[noreturn]] void throw_errno(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}

void set_nonblock(int fd) {
    const int fl = ::fcntl(fd, F_GETFL);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

void set_cloexec(int fd) {
    const int fl = ::fcntl(fd, F_GETFD);
    if (fl >= 0) ::fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

// Linux: writev() nie przyjmuje MSG_NOSIGNAL, więc zapis do zamkniętego gniazda
// zabiłby proces. macOS: Connection ustawia SO_NOSIGPIPE per gniazdo.
void ignore_sigpipe() {
#ifdef __linux__
    ::signal(SIGPIPE, SIG_IGN);
#endif
}

}  // namespace

void Server::hello_handler(const Request&, Response& resp) {
    resp.set_body_view("Hello, World!");  // 13 bajtów
}

Server::Server(ServerConfig cfg, Handler handler) : cfg_(std::move(cfg)), handler_(std::move(handler)) {
    if (cfg_.workers == 0) throw std::invalid_argument("Server: workers must be >= 1");
    if (!handler_) throw std::invalid_argument("Server: handler must not be empty");
}

Server::~Server() {
    stop();
}

void Server::open_listener() {
    ignore_sigpipe();

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) throw_errno("socket");
    struct Guard {  // zamyka fd, jeśli któryś krok niżej rzuci
        int fd;
        ~Guard() { if (fd >= 0) ::close(fd); }
    } guard{fd};

    set_cloexec(fd);
    const int one = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) throw_errno("setsockopt(SO_REUSEADDR)");

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg_.port);
    if (::inet_pton(AF_INET, cfg_.bind_address.c_str(), &addr.sin_addr) != 1) {
        throw std::invalid_argument("Server: invalid IPv4 bind_address: " + cfg_.bind_address);
    }
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) throw_errno("bind");
    if (::listen(fd, cfg_.backlog) != 0) throw_errno("listen");
    set_nonblock(fd);

    sockaddr_in bound{};
    socklen_t len = sizeof bound;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) != 0) throw_errno("getsockname");
    port_.store(ntohs(bound.sin_port));

    listen_fd_ = fd;
    guard.fd = -1;
}

void Server::bind() {
    std::lock_guard lock(mu_);
    if (state_ == State::Stopped) throw std::logic_error("Server: already stopped");
    if (listen_fd_ < 0) open_listener();
}

void Server::request_stop() noexcept {
    stopping_.store(true);
    acceptor_waker_.wake();
}

void Server::close_listener() {
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void Server::run() {
    {
        std::lock_guard lock(mu_);
        if (state_ == State::Stopped) return;  // stop() wygrał przed uruchomieniem
        if (state_ == State::Running) throw std::logic_error("Server: run() already active");
        state_ = State::Running;
        try {
            if (listen_fd_ < 0) open_listener();
        } catch (...) {
            state_ = State::Stopped;
            cv_.notify_all();
            throw;
        }
    }

    try {
        workers_.reserve(cfg_.workers);
        for (std::size_t i = 0; i < cfg_.workers; ++i) {
            workers_.push_back(std::make_unique<Worker>(handler_, cfg_.connection));
            workers_.back()->start();
        }
        accept_loop();
    } catch (...) {
        teardown();
        throw;
    }
    teardown();
}

void Server::accept_loop() {
    Poller poller;
    if (!poller.add(listen_fd_, poll_event::kReadable) ||
        !poller.add(acceptor_waker_.get_fd(), poll_event::kReadable)) {
        throw_errno("acceptor: register fds");
    }
    std::array<PollEvent, 16> events;
    while (!stopping_.load()) {
        const int n = poller.wait(events, kTickMs);
        if (n < 0) break;
        for (int i = 0; i < n; ++i) {
            const int fd = events[static_cast<std::size_t>(i)].fd;
            if (fd == acceptor_waker_.get_fd()) {
                acceptor_waker_.drain();
            } else {
                accept_ready();
            }
        }
    }
}

void Server::accept_ready() {
    for (int i = 0; i < kMaxAcceptsPerEvent; ++i) {
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EPROTO) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
                // Brak zasobów: gniazdo nasłuchujące zostaje gotowe (level-triggered), więc bez
                // pauzy kręcilibyśmy się w kółko. Znane ograniczenie: czekające połączenia
                // dostaną się, gdy tylko fd się zwolnią.
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return;
        }
        set_cloexec(fd);
        set_nonblock(fd);
        // Round-robin; po submit() fd należy do Workera.
        workers_[next_worker_]->submit(fd);
        next_worker_ = (next_worker_ + 1) % workers_.size();
    }
}

void Server::teardown() {
    {
        std::lock_guard lock(mu_);
        close_listener();  // nowe połączenia są odrzucane od tej chwili
    }
    for (auto& w : workers_) w->request_stop();  // stop_token + Waker
    for (auto& w : workers_) w->join();
    workers_.clear();
    {
        std::lock_guard lock(mu_);
        state_ = State::Stopped;
        // notify_all POD blokadą, a nie po niej: to ostatnie użycie obiektu przez wątek run().
        // Czekający w stop() (np. w ~Server) wróci dopiero po zwolnieniu mu_, więc nie
        // zniszczy cv_/mu_ ani nie zwolni pamięci, gdy ten wątek jeszcze z nich korzysta.
        cv_.notify_all();
    }
    // Od tej chwili wątek run() nie dotyka żadnego składowego Servera.
}

void Server::stop() {
    request_stop();
    std::unique_lock lock(mu_);
    if (state_ == State::Idle) {
        close_listener();  // bind() bez run()
        state_ = State::Stopped;
        cv_.notify_all();
        return;
    }
    cv_.wait(lock, [this] { return state_ == State::Stopped; });
}

}  // namespace httpd
