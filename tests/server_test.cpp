// Napisane z pomocą AI (Claude).
// Weryfikacja: testy end-to-end na prawdziwym TCP (loopback, port efemeryczny)
// uruchomione w buildzie Debug z ASan/UBSan oraz TSan. Klient testowy ma timeouty
// odbioru, więc zawieszony serwer kończy test porażką, a nie wisi.
#include <gtest/gtest.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "httpd/server.hpp"

namespace {

using httpd::Request;
using httpd::Response;
using httpd::Server;
using httpd::ServerConfig;
using namespace std::chrono_literals;

// ----------------------------------------------------------------- klient TCP

class Client {
public:
    explicit Client(std::uint16_t port) {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) return;
        timeval tv{5, 0};  // zawieszony serwer => porażka testu, nie zawieszenie
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        const int one = 1;
        ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
        ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        if (::connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            connect_errno_ = errno;
            ::close(fd_);
            fd_ = -1;
        }
    }
    ~Client() { if (fd_ >= 0) ::close(fd_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool connected() const { return fd_ >= 0; }
    int connect_errno() const { return connect_errno_; }

    bool send(std::string_view s) {
        std::size_t off = 0;
        while (off < s.size()) {
            const ssize_t n = ::write(fd_, s.data() + off, s.size() - off);
            if (n <= 0) return false;
            off += static_cast<std::size_t>(n);
        }
        return true;
    }

    // Jedna pełna odpowiedź (nagłówki + body wg Content-Length). "" przy EOF/timeoucie.
    std::string read_response(std::chrono::microseconds pause_between_reads = 0us) {
        for (;;) {
            const auto hdr_end = buf_.find("\r\n\r\n");
            if (hdr_end != std::string::npos) {
                std::size_t len = 0;
                const auto cl = buf_.find("Content-Length: ");
                if (cl != std::string::npos && cl < hdr_end) len = std::stoull(buf_.substr(cl + 16));
                const std::size_t total = hdr_end + 4 + len;
                if (buf_.size() >= total) {
                    std::string resp = buf_.substr(0, total);
                    buf_.erase(0, total);
                    return resp;
                }
            }
            char tmp[65536];
            const ssize_t n = ::read(fd_, tmp, sizeof tmp);
            if (n <= 0) {
                eof_ = n == 0;
                return "";
            }
            buf_.append(tmp, static_cast<std::size_t>(n));
            if (pause_between_reads.count() > 0) std::this_thread::sleep_for(pause_between_reads);
        }
    }

    // true, gdy serwer zamknął połączenie (odczyt zwrócił 0).
    bool wait_eof() {
        char tmp[4096];
        for (;;) {
            const ssize_t n = ::read(fd_, tmp, sizeof tmp);
            if (n == 0) return true;
            if (n < 0) return false;  // timeout albo błąd: serwer NIE zamknął
        }
    }

    void abort_with_rst() {
        linger l{1, 0};
        ::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &l, sizeof l);
        ::close(fd_);
        fd_ = -1;
    }

private:
    int fd_ = -1;
    int connect_errno_ = 0;
    bool eof_ = false;
    std::string buf_;
};

std::string body_of(const std::string& resp) {
    const auto p = resp.find("\r\n\r\n");
    return p == std::string::npos ? "" : resp.substr(p + 4);
}

std::string get(std::string_view path = "/", std::string_view extra = "") {
    return "GET " + std::string(path) + " HTTP/1.1\r\nHost: localhost\r\n" + std::string(extra) + "\r\n";
}

std::size_t open_fd_count() {
    std::size_t n = 0;
    if (DIR* d = ::opendir("/dev/fd")) {
        while (::readdir(d)) ++n;
        ::closedir(d);
    }
    return n;
}

const std::string& big_body() {
    static const std::string b = [] {
        std::string s(4 << 20, '\0');
        for (std::size_t i = 0; i < s.size(); ++i) s[i] = static_cast<char>('a' + (i * 13 + i / 977) % 26);
        return s;
    }();
    return b;
}

// -------------------------------------------------------------------- fixture

class ServerTest : public ::testing::Test {
protected:
    static ServerConfig test_config(std::size_t workers = 4) {
        ServerConfig c;
        c.bind_address = "127.0.0.1";
        c.port = 0;  // efemeryczny
        c.workers = workers;
        return c;
    }

    void start(ServerConfig cfg = test_config()) {
        server_ = std::make_unique<Server>(std::move(cfg));
        launch();
    }
    void start(ServerConfig cfg, Server::Handler h) {
        server_ = std::make_unique<Server>(std::move(cfg), std::move(h));
        launch();
    }

    void TearDown() override {
        if (server_) server_->stop();
        if (thread_.joinable()) thread_.join();
    }

    std::uint16_t port() const { return server_->port(); }

    std::unique_ptr<Server> server_;
    std::thread thread_;

private:
    void launch() {
        server_->bind();
        ASSERT_NE(server_->port(), 0);
        // Wątek dostaje surowy wskaźnik BY VALUE: nie czyta zmiennej server_, którą test
        // może wyzerować (server_.reset()) z innego wątku, bo to byłby wyścig w samym teście.
        Server* srv = server_.get();
        thread_ = std::thread([srv] { srv->run(); });
    }
};

}  // namespace

// ============================================================ podstawy / protokół

TEST_F(ServerTest, ListensOnEphemeralPortAndSaysHello) {
    start();
    EXPECT_NE(port(), 0);
    Client c(port());
    ASSERT_TRUE(c.connected());
    ASSERT_TRUE(c.send(get()));
    const std::string resp = c.read_response();
    EXPECT_EQ(resp.rfind("HTTP/1.1 200 OK\r\n", 0), 0u) << resp;
    EXPECT_NE(resp.find("Content-Length: 13\r\n"), std::string::npos);
    EXPECT_EQ(body_of(resp), "Hello, World!");
}

TEST_F(ServerTest, KeepAliveServesManyRequestsOnOneConnection) {
    start();
    Client c(port());
    ASSERT_TRUE(c.connected());
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(c.send(get("/k" + std::to_string(i)))) << i;
        const std::string resp = c.read_response();
        ASSERT_FALSE(resp.empty()) << "request " << i;
        EXPECT_EQ(body_of(resp), "Hello, World!");
        EXPECT_NE(resp.find("Connection: keep-alive\r\n"), std::string::npos);
    }
}

TEST_F(ServerTest, ConnectionCloseClosesAfterResponse) {
    start();
    Client c(port());
    ASSERT_TRUE(c.connected());
    ASSERT_TRUE(c.send(get("/", "Connection: close\r\n")));
    const std::string resp = c.read_response();
    EXPECT_EQ(body_of(resp), "Hello, World!");
    EXPECT_NE(resp.find("Connection: close\r\n"), std::string::npos);
    EXPECT_TRUE(c.wait_eof()) << "serwer powinien zamknąć połączenie";
}

TEST_F(ServerTest, Http10ClosesByDefault) {
    start();
    Client c(port());
    ASSERT_TRUE(c.send("GET / HTTP/1.0\r\n\r\n"));
    EXPECT_EQ(body_of(c.read_response()), "Hello, World!");
    EXPECT_TRUE(c.wait_eof());
}

TEST_F(ServerTest, PipelinedRequestsOverTcp) {
    start();
    Client c(port());
    ASSERT_TRUE(c.send(get("/1") + get("/2") + get("/3", "Connection: close\r\n")));
    for (int i = 0; i < 3; ++i) EXPECT_EQ(body_of(c.read_response()), "Hello, World!") << i;
    EXPECT_TRUE(c.wait_eof());
}

TEST_F(ServerTest, RequestSplitIntoManyTcpSegments) {
    start();
    Client c(port());
    const std::string req = "POST /p HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello";
    for (std::size_t i = 0; i < req.size(); ++i) {
        ASSERT_TRUE(c.send(std::string_view(req).substr(i, 1)));
        if (i % 4 == 0) std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(body_of(c.read_response()), "Hello, World!");
}

TEST_F(ServerTest, MalformedRequestGets400AndClose) {
    start();
    Client c(port());
    ASSERT_TRUE(c.send("this is not http\r\n\r\n"));
    const std::string resp = c.read_response();
    EXPECT_EQ(resp.rfind("HTTP/1.1 400 Bad Request\r\n", 0), 0u) << resp;
    EXPECT_TRUE(c.wait_eof());
}

TEST_F(ServerTest, CustomHandlerRouting) {
    start(test_config(), [](const Request& r, Response& resp) {
        if (r.path == "/hi") {
            resp.set_body("hi there");
        } else {
            resp.status = 404;
            resp.set_body("nope");
        }
    });
    Client c(port());
    ASSERT_TRUE(c.send(get("/hi")));
    EXPECT_EQ(body_of(c.read_response()), "hi there");
    ASSERT_TRUE(c.send(get("/other")));
    const std::string r2 = c.read_response();
    EXPECT_EQ(r2.rfind("HTTP/1.1 404 Not Found\r\n", 0), 0u);
    EXPECT_EQ(body_of(r2), "nope");
}

TEST_F(ServerTest, ThrowingHandlerGives500ButServerSurvives) {
    std::atomic<int> n{0};
    start(test_config(), [&](const Request&, Response& resp) {
        if (n.fetch_add(1) == 0) throw std::runtime_error("boom");
        resp.set_body("fine");
    });
    {
        Client c(port());
        ASSERT_TRUE(c.send(get()));
        EXPECT_EQ(c.read_response().rfind("HTTP/1.1 500 ", 0), 0u);
        EXPECT_TRUE(c.wait_eof());
    }
    Client c2(port());
    ASSERT_TRUE(c2.send(get()));
    EXPECT_EQ(body_of(c2.read_response()), "fine");
}

// ================================================================ model wątkowy

TEST_F(ServerTest, ConnectionsAreDistributedRoundRobinAcrossWorkers) {
    std::mutex mu;
    std::set<std::thread::id> threads;
    start(test_config(4), [&](const Request&, Response& resp) {
        {
            std::lock_guard lock(mu);
            threads.insert(std::this_thread::get_id());
        }
        resp.set_body_view("x");
    });
    // 8 połączeń otwieranych po kolei, każde obsłużone zanim otworzymy następne,
    // więc kolejność accept() == kolejność połączeń => dokładnie 2 na workera.
    std::vector<std::unique_ptr<Client>> clients;
    for (int i = 0; i < 8; ++i) {
        clients.push_back(std::make_unique<Client>(port()));
        ASSERT_TRUE(clients.back()->connected());
        ASSERT_TRUE(clients.back()->send(get()));
        ASSERT_FALSE(clients.back()->read_response().empty());
    }
    std::lock_guard lock(mu);
    EXPECT_EQ(threads.size(), 4u);
}

TEST_F(ServerTest, ManyConcurrentKeepAliveClients) {
    start(test_config(4));
    constexpr int kClients = 32;
    constexpr int kRequests = 25;
    std::atomic<int> ok{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kClients; ++t) {
        ts.emplace_back([&, t] {
            Client c(port());
            if (!c.connected()) return;
            for (int i = 0; i < kRequests; ++i) {
                if (!c.send(get("/c" + std::to_string(t)))) return;
                if (body_of(c.read_response()) != "Hello, World!") return;
                ok.fetch_add(1);
            }
        });
    }
    for (auto& t : ts) t.join();
    EXPECT_EQ(ok.load(), kClients * kRequests);
}

TEST_F(ServerTest, SlowReaderOfLargeResponseGetsEveryByte) {
    start(test_config(2), [](const Request&, Response& resp) { resp.set_body_view(big_body()); });
    Client c(port());
    ASSERT_TRUE(c.send(get()));
    // Wolny odbiorca: prawdziwy backpressure TCP (4 MiB >> bufory gniazd).
    const std::string resp = c.read_response(300us);
    ASSERT_FALSE(resp.empty());
    EXPECT_EQ(body_of(resp), big_body());
}

TEST_F(ServerTest, SlowReaderDoesNotBlockOtherConnectionsOnSameWorker) {
    // Jeden worker: wolny odbiorca i szybki klient dzielą jedną pętlę zdarzeń.
    start(test_config(1), [](const Request& r, Response& resp) {
        if (r.path == "/big") resp.set_body_view(big_body());
        else resp.set_body_view("small");
    });
    Client slow(port());
    ASSERT_TRUE(slow.send(get("/big")));  // i NIE czytamy: odpowiedź utknie w gnieździe
    std::this_thread::sleep_for(50ms);

    Client fast(port());
    ASSERT_TRUE(fast.send(get("/small")));
    EXPECT_EQ(body_of(fast.read_response()), "small");  // gdyby worker blokował, timeout 5 s => porażka
}

TEST_F(ServerTest, ClientDisconnectsDoNotHurtTheServer) {
    start(test_config(2));
    {
        Client c(port());
        ASSERT_TRUE(c.send("GET /half HTTP/1.1\r\nHo"));  // pół żądania i zamknięcie
    }
    {
        Client c(port());
        ASSERT_TRUE(c.send(get()));
        c.abort_with_rst();  // RST przed odebraniem odpowiedzi
    }
    {
        Client c(port());  // połączenie bez żadnych danych
    }
    Client ok(port());
    ASSERT_TRUE(ok.send(get()));
    EXPECT_EQ(body_of(ok.read_response()), "Hello, World!");
}

TEST_F(ServerTest, NoFileDescriptorLeakAfterManyConnections) {
    start(test_config(3));
    {   // rozgrzewka: pierwsze połączenia mogą zaalokować wewnętrzne zasoby
        Client c(port());
        ASSERT_TRUE(c.send(get()));
        c.read_response();
    }
    std::this_thread::sleep_for(100ms);
    const std::size_t baseline = open_fd_count();

    for (int i = 0; i < 300; ++i) {
        Client c(port());
        ASSERT_TRUE(c.connected()) << i;
        switch (i % 3) {
            case 0: c.send(get("/", "Connection: close\r\n")); c.read_response(); break;
            case 1: c.send(get()); c.read_response(); break;  // zamknięcie przez klienta
            default: c.send("GET /partial HT"); break;       // porzucone w połowie
        }
    }
    // Workery zamykają asynchronicznie: czekamy aż liczba fd wróci do stanu wyjściowego.
    std::size_t now = open_fd_count();
    for (int i = 0; i < 100 && now > baseline; ++i) {
        std::this_thread::sleep_for(50ms);
        now = open_fd_count();
    }
    EXPECT_LE(now, baseline) << "wyciek deskryptorów po 300 połączeniach";
}

// ============================================================ zamykanie / błędy

TEST_F(ServerTest, GracefulStopClosesListenerAndConnections) {
    start(test_config(3));
    const std::uint16_t p = port();
    std::vector<std::unique_ptr<Client>> clients;
    for (int i = 0; i < 6; ++i) {
        clients.push_back(std::make_unique<Client>(p));
        ASSERT_TRUE(clients.back()->send(get()));
        ASSERT_EQ(body_of(clients.back()->read_response()), "Hello, World!");
    }

    const auto t0 = std::chrono::steady_clock::now();
    server_->stop();  // blokuje do pełnego zamknięcia
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_LT(ms, 500) << "stop() powinien wybudzić wątki przez Waker, nie czekać na tick (1 s)";

    for (auto& c : clients) EXPECT_TRUE(c->wait_eof());  // workery zamknęły połączenia
    Client late(p);
    EXPECT_FALSE(late.connected());  // listener zamknięty
    EXPECT_EQ(late.connect_errno(), ECONNREFUSED);

    thread_.join();  // run() wróciło
}

TEST_F(ServerTest, StopIsIdempotentAndRunReturns) {
    start();
    server_->stop();
    server_->stop();
    server_->request_stop();
    thread_.join();
}

TEST_F(ServerTest, StopBeforeRunMakesRunReturnImmediately) {
    server_ = std::make_unique<Server>(test_config());
    server_->bind();
    const std::uint16_t p = server_->port();
    server_->stop();
    server_->run();  // nic nie robi, nie blokuje
    Client c(p);
    EXPECT_FALSE(c.connected());
    EXPECT_THROW(server_->bind(), std::logic_error);
}

TEST_F(ServerTest, StopWhileResponseIsStuckDoesNotHang) {
    start(test_config(1), [](const Request&, Response& resp) { resp.set_body_view(big_body()); });
    Client c(port());
    ASSERT_TRUE(c.send(get()));  // nie czytamy: worker trzyma niedokończony zapis
    std::this_thread::sleep_for(100ms);
    const auto t0 = std::chrono::steady_clock::now();
    server_->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, 2s);
}

TEST_F(ServerTest, DestructorStopsRunningServer) {
    start();
    Client c(port());
    ASSERT_TRUE(c.send(get()));
    ASSERT_FALSE(c.read_response().empty());
    server_.reset();  // ~Server() => stop(), run() w wątku wraca
    thread_.join();
}

// Regresja wyścigu o czas życia: ~Server() nie może zwolnić pamięci, z której wątek run()
// jeszcze korzysta (kończy teardown() i budzi czekającego w stop()). Powtarzane, bo okno
// jest wąskie; najbardziej wartościowe pod TSan.
TEST_F(ServerTest, DestroyingServerWhileRunIsWindingDownIsSafe) {
    for (int i = 0; i < 100; ++i) {
        auto srv = std::make_unique<Server>(test_config(2));
        srv->bind();
        const std::uint16_t p = srv->port();
        Server* raw = srv.get();
        std::thread t([raw] { raw->run(); });

        // Jedno żądanie gwarantuje, że run() już działa (bez tego moglibyśmy zniszczyć
        // obiekt, zanim wątek w ogóle wejdzie do run(): to użycie po zniszczeniu w teście).
        bool ok = false;
        {
            Client c(p);
            ok = c.connected() && c.send(get()) && !c.read_response().empty();
        }
        srv.reset();  // ~Server() => stop() w trakcie teardown() wątku run()
        t.join();
        ASSERT_TRUE(ok) << "iteracja " << i;
    }
}

TEST(ServerConfigTest, RejectsInvalidArguments) {
    ServerConfig c;
    c.workers = 0;
    EXPECT_THROW(Server{c}, std::invalid_argument);
    EXPECT_THROW(Server(ServerConfig{}, Server::Handler{}), std::invalid_argument);

    ServerConfig bad;
    bad.bind_address = "not an ip";
    Server s(bad);
    EXPECT_THROW(s.bind(), std::invalid_argument);
}

TEST_F(ServerTest, BindingToBusyPortThrows) {
    start();
    ServerConfig cfg = test_config();
    cfg.port = port();
    Server second(cfg);
    EXPECT_THROW(second.bind(), std::system_error);
}
