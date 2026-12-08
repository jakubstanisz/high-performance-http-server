// Napisane z pomocą AI (Claude).
// Weryfikacja: uruchomione w buildzie Debug z ASan/UBSan oraz TSan na prawdziwym
// socketpair(AF_UNIX). Na macOS bufor takiego gniazda to ~8 KB, więc odpowiedzi
// rzędu setek KB zawsze wymuszają częściowe writev i ścieżkę backpressure.
#include <gtest/gtest.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "httpd/connection.hpp"
#include "httpd/poller.hpp"

namespace {

using httpd::Connection;
using httpd::ConnectionLimits;
using httpd::Outcome;
using httpd::ParserLimits;
using httpd::Phase;
using httpd::Request;
using httpd::Response;
namespace pe = httpd::poll_event;

std::string pattern(std::size_t n) {
    std::string s(n, '\0');
    for (std::size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (i * 7 + i / 251) % 26);
    return s;
}

const std::string& big_body() {
    static const std::string b = pattern(1 << 20);  // 1 MiB, zawsze większe niż bufor gniazda
    return b;
}

constexpr std::string_view kBody(std::string_view resp) {
    const auto p = resp.find("\r\n\r\n");
    return p == std::string_view::npos ? std::string_view{} : resp.substr(p + 4);
}

class ConnectionTest : public ::testing::Test {
protected:
    void SetUp() override {
        ::signal(SIGPIPE, SIG_IGN);  // Linux: writev nie ma MSG_NOSIGNAL (macOS ma SO_NOSIGPIPE)
        int sv[2];
        ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
        conn_fd_ = sv[0];
        peer_ = sv[1];
        ::fcntl(peer_, F_SETFL, ::fcntl(peer_, F_GETFL) | O_NONBLOCK);
        handler_ = [this](const Request& r, Response& resp) {
            ++calls_;
            resp.set_body("hello " + std::string(r.path));
        };
    }

    void TearDown() override {
        conn_.reset();
        if (peer_ >= 0) ::close(peer_);
    }

    void make(ConnectionLimits lim = {}) { conn_ = std::make_unique<Connection>(conn_fd_, handler_, lim); }

    // Symulacja pętli zdarzeń level-triggered: wołamy to, na co Connection czeka
    // (interest()), dopóki fd jest gotowy. Zwraca Open, gdy nic więcej do zrobienia.
    Outcome pump() {
        for (int i = 0; i < 1'000'000; ++i) {
            const std::uint32_t want = conn_->interest();
            if (want == 0) return Outcome::Closed;
            pollfd p{conn_->fd(), static_cast<short>((want & pe::kReadable ? POLLIN : 0) |
                                                     (want & pe::kWritable ? POLLOUT : 0)), 0};
            if (::poll(&p, 1, 0) <= 0) return Outcome::Open;
            const Outcome o = (want & pe::kWritable) ? conn_->on_writable() : conn_->on_readable();
            if (o == Outcome::Closed) return o;
        }
        ADD_FAILURE() << "pump(): nie kończy się (zapętlenie)";
        return Outcome::Open;
    }

    // Wysyła `request` z peera i zbiera wszystko, co serwer odeśle, aż nie będzie postępu.
    std::string exchange(std::string_view request, Outcome* last = nullptr) {
        std::string received;
        std::size_t off = 0;
        Outcome o = Outcome::Open;
        for (int iter = 0; iter < 1'000'000; ++iter) {
            bool progress = false;
            while (off < request.size()) {
                const ssize_t n = ::write(peer_, request.data() + off, request.size() - off);
                if (n <= 0) break;
                off += static_cast<std::size_t>(n);
                progress = true;
            }
            o = pump();
            char buf[65536];
            ssize_t n;
            while ((n = ::read(peer_, buf, sizeof buf)) > 0) {
                received.append(buf, static_cast<std::size_t>(n));
                progress = true;
            }
            if (!progress && off == request.size()) break;
        }
        if (last) *last = o;
        return received;
    }

    std::string drain_peer() {
        std::string out;
        char buf[65536];
        ssize_t n;
        while ((n = ::read(peer_, buf, sizeof buf)) > 0) out.append(buf, static_cast<std::size_t>(n));
        return out;
    }

    bool peer_sees_eof() {
        char c;
        return ::read(peer_, &c, 1) == 0;
    }

    static std::string get(std::string_view path, std::string_view extra = "") {
        return "GET " + std::string(path) + " HTTP/1.1\r\nHost: h\r\n" + std::string(extra) + "\r\n";
    }

    int conn_fd_ = -1;
    int peer_ = -1;
    Connection::Handler handler_;
    int calls_ = 0;
    std::unique_ptr<Connection> conn_;
};

}  // namespace

// ----------------------------------------------------------- podstawy / keep-alive

TEST_F(ConnectionTest, ConstructorMakesSocketNonBlocking) {
    ::fcntl(conn_fd_, F_SETFL, ::fcntl(conn_fd_, F_GETFL) & ~O_NONBLOCK);
    make();
    EXPECT_TRUE(::fcntl(conn_fd_, F_GETFL) & O_NONBLOCK);
    EXPECT_EQ(conn_->fd(), conn_fd_);
}

TEST_F(ConnectionTest, ServesRequestAndKeepsAliveByDefault) {
    make();
    Outcome o;
    const std::string resp = exchange(get("/x"), &o);
    EXPECT_EQ(o, Outcome::Open);
    EXPECT_EQ(resp.rfind("HTTP/1.1 200 OK\r\n", 0), 0u) << resp;
    EXPECT_NE(resp.find("Content-Length: 8\r\n"), std::string::npos) << resp;
    EXPECT_NE(resp.find("Connection: keep-alive\r\n"), std::string::npos);
    EXPECT_EQ(kBody(resp), "hello /x");
    EXPECT_EQ(conn_->interest(), pe::kReadable);
    EXPECT_EQ(conn_->phase(), Phase::Idle);
}

TEST_F(ConnectionTest, SeveralSequentialRequestsReuseTheConnection) {
    make();
    for (int i = 0; i < 5; ++i) {
        const std::string path = "/r" + std::to_string(i);
        const std::string resp = exchange(get(path));
        EXPECT_EQ(kBody(resp), "hello " + path);
    }
    EXPECT_EQ(calls_, 5);
    EXPECT_EQ(conn_->phase(), Phase::Idle);
}

TEST_F(ConnectionTest, ConnectionCloseClosesAfterResponse) {
    make();
    Outcome o;
    const std::string resp = exchange(get("/c", "Connection: close\r\n"), &o);
    EXPECT_EQ(o, Outcome::Closed);
    EXPECT_EQ(kBody(resp), "hello /c");
    EXPECT_NE(resp.find("Connection: close\r\n"), std::string::npos);
    EXPECT_EQ(conn_->interest(), 0u);
    EXPECT_EQ(conn_->phase(), Phase::Closed);
    conn_.reset();  // destruktor zamyka fd => peer widzi EOF
    EXPECT_TRUE(peer_sees_eof());
}

TEST_F(ConnectionTest, Http10ClosesUnlessKeepAliveRequested) {
    make();
    Outcome o;
    exchange("GET / HTTP/1.0\r\n\r\n", &o);
    EXPECT_EQ(o, Outcome::Closed);
}

TEST_F(ConnectionTest, Http10KeepAliveStaysOpen) {
    make();
    Outcome o;
    const std::string resp = exchange("GET /k HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", &o);
    EXPECT_EQ(o, Outcome::Open);
    EXPECT_NE(resp.find("Connection: keep-alive\r\n"), std::string::npos);
}

TEST_F(ConnectionTest, HandlerControlsStatusAndContentType) {
    handler_ = [](const Request&, Response& r) {
        r.status = 404;
        r.content_type = "application/json";
        r.set_body("{}");
    };
    make();
    const std::string resp = exchange(get("/"));
    EXPECT_EQ(resp.rfind("HTTP/1.1 404 Not Found\r\n", 0), 0u) << resp;
    EXPECT_NE(resp.find("Content-Type: application/json\r\n"), std::string::npos);
    EXPECT_EQ(kBody(resp), "{}");
}

TEST_F(ConnectionTest, HeadSendsContentLengthButNoBody) {
    make();
    const std::string resp = exchange("HEAD /h HTTP/1.1\r\nHost: h\r\n\r\n");
    EXPECT_NE(resp.find("Content-Length: 8\r\n"), std::string::npos);  // "hello /h"
    EXPECT_EQ(kBody(resp), "");
    EXPECT_EQ(conn_->interest(), pe::kReadable);
}

// ------------------------------------------------------ pipelining i częściowe dane

TEST_F(ConnectionTest, PipelinedRequestsAreAnsweredInOrder) {
    make();
    const std::string resp = exchange(get("/a") + get("/b") + get("/c"));
    const auto a = resp.find("hello /a");
    const auto b = resp.find("hello /b");
    const auto c = resp.find("hello /c");
    ASSERT_NE(a, std::string::npos) << resp;
    ASSERT_NE(b, std::string::npos);
    ASSERT_NE(c, std::string::npos);
    EXPECT_LT(a, b);
    EXPECT_LT(b, c);
    EXPECT_EQ(calls_, 3);
}

TEST_F(ConnectionTest, PartialRequestWaitsThenCompletes) {
    make();
    const std::string full = get("/p");
    const std::size_t half = full.size() / 2;
    EXPECT_EQ(exchange(std::string_view(full).substr(0, half)), "");
    EXPECT_EQ(conn_->phase(), Phase::ReadingRequest);
    EXPECT_EQ(calls_, 0);

    const std::string resp = exchange(std::string_view(full).substr(half));
    EXPECT_EQ(kBody(resp), "hello /p");
    EXPECT_EQ(conn_->phase(), Phase::Idle);
}

TEST_F(ConnectionTest, ByteByByteWithBufferGrowth) {
    handler_ = [this](const Request& r, Response& resp) {
        ++calls_;
        resp.set_body(std::string(r.body.data(), r.body.size()));
    };
    ConnectionLimits lim;
    lim.initial_read_buffer = 8;  // wymusza wielokrotną realokację w trakcie jednego żądania
    make(lim);
    const std::string body = pattern(5000);
    const std::string req = "POST /e HTTP/1.1\r\nHost: h\r\nContent-Length: 5000\r\n\r\n" + body;

    std::string received;
    for (const char c : req) {
        ASSERT_EQ(::write(peer_, &c, 1), 1);
        ASSERT_EQ(conn_->on_readable(), Outcome::Open);
        received += drain_peer();
    }
    received += exchange("");  // dopompuj ewentualny zaległy zapis
    EXPECT_EQ(calls_, 1);
    EXPECT_EQ(kBody(received), body);
    EXPECT_GT(conn_->read_buffer_capacity(), 8u);
}

TEST_F(ConnectionTest, LeftoverPartialRequestSurvivesIdleCompaction) {
    make();
    const std::string r1 = get("/one");
    const std::string r2 = get("/two");
    const std::size_t cut = r2.size() / 2;
    // req1 w całości + początek req2 w jednym zapisie => po odpowiedzi 1 bufor
    // jest kompaktowany z niedokończonym req2 na końcu.
    std::string first = exchange(r1 + r2.substr(0, cut));
    EXPECT_EQ(kBody(first), "hello /one");
    EXPECT_EQ(conn_->phase(), Phase::ReadingRequest);

    const std::string second = exchange(r2.substr(cut));
    EXPECT_EQ(kBody(second), "hello /two");
    EXPECT_EQ(calls_, 2);
}

// --------------------------------------------------------------- backpressure

TEST_F(ConnectionTest, SlowReaderTriggersWritableInterestAndStopsReading) {
    handler_ = [this](const Request&, Response& r) {
        ++calls_;
        r.set_body_view(big_body());
    };
    make();

    // Żądanie A -> odpowiedź 1 MiB, która nie zmieści się w gnieździe.
    ASSERT_GT(::write(peer_, get("/A").data(), get("/A").size()), 0);
    ASSERT_EQ(conn_->on_readable(), Outcome::Open);
    EXPECT_EQ(conn_->interest(), pe::kWritable);  // zapisujemy offset i prosimy o EPOLLOUT
    EXPECT_EQ(conn_->phase(), Phase::WritingResponse);
    EXPECT_EQ(calls_, 1);

    // Żądanie B przychodzi, gdy A jeszcze wychodzi: NIE wolno go czytać.
    const std::string reqB = get("/B");
    ASSERT_GT(::write(peer_, reqB.data(), reqB.size()), 0);
    EXPECT_EQ(conn_->on_readable(), Outcome::Open);
    EXPECT_EQ(calls_, 1);
    EXPECT_EQ(conn_->interest(), pe::kWritable);

    // Peer odbiera A; B nadal nieprzeczytane do końca zapisu.
    std::string received;
    std::size_t expect = 0;
    for (int i = 0; i < 1'000'000; ++i) {
        received += drain_peer();
        if (conn_->interest() & pe::kWritable) {
            conn_->on_writable();
        } else {
            break;
        }
        (void)expect;
    }
    received += drain_peer();
    ASSERT_EQ(conn_->interest(), pe::kReadable);
    EXPECT_EQ(calls_, 1);  // B wciąż czeka w gnieździe
    ASSERT_GE(received.size(), big_body().size());
    EXPECT_EQ(kBody(received), big_body());  // dokładnie 1 MiB, bez przeplotu z B

    // Teraz czytamy B.
    ASSERT_EQ(conn_->on_readable(), Outcome::Open);
    EXPECT_EQ(calls_, 2);
    EXPECT_EQ(conn_->interest(), pe::kWritable);
}

TEST_F(ConnectionTest, BufferedPipelinedRequestIsServedFromOnWritableAlone) {
    // Oba żądania trafiają do bufora jednym odczytem. Po dokończeniu odpowiedzi 1
    // gniazdo jest puste, więc poller NIE zgłosi gotowości do odczytu: odpowiedź 2
    // musi ruszyć z on_writable().
    handler_ = [this](const Request& r, Response& resp) {
        ++calls_;
        resp.set_body_view(r.path == "/first" ? std::string_view(big_body()) : std::string_view("second"));
    };
    make();
    const std::string both = get("/first") + get("/second");
    ASSERT_EQ(static_cast<std::size_t>(::write(peer_, both.data(), both.size())), both.size());
    ASSERT_EQ(conn_->on_readable(), Outcome::Open);  // jeden odczyt: oba żądania w buforze
    EXPECT_EQ(calls_, 1);
    ASSERT_EQ(conn_->interest(), pe::kWritable);

    std::string received;
    for (int i = 0; i < 1'000'000 && (conn_->interest() & pe::kWritable); ++i) {
        received += drain_peer();
        conn_->on_writable();  // WYŁĄCZNIE on_writable, nigdy on_readable
    }
    received += drain_peer();

    EXPECT_EQ(calls_, 2);
    const auto second = received.rfind("HTTP/1.1 200 OK");
    ASSERT_NE(second, std::string::npos);
    EXPECT_EQ(kBody(std::string_view(received).substr(second)), "second");
    EXPECT_EQ(conn_->interest(), pe::kReadable);
}

TEST_F(ConnectionTest, EchoOfRequestBodyStaysValidWhileResponseIsPending) {
    // Body odpowiedzi to WIDOK w bufor odczytu. Bufor nie może być kompaktowany
    // ani realokowany, dopóki odpowiedź nie wyjdzie w całości (ASan złapałby UAF).
    handler_ = [this](const Request& r, Response& resp) {
        ++calls_;
        resp.set_body_view({r.body.data(), r.body.size()});
    };
    ConnectionLimits lim;
    lim.initial_read_buffer = 64;
    make(lim);
    const std::string body = pattern(100 * 1024);
    const std::string req = "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: " + std::to_string(body.size()) +
                            "\r\n\r\n" + body;
    const std::string resp = exchange(req);
    EXPECT_EQ(calls_, 1);
    EXPECT_EQ(kBody(resp), body);
}

// ------------------------------------------------------------------- błędy

TEST_F(ConnectionTest, MalformedRequestsGetErrorResponseAndClose) {
    struct Case { std::string_view name; std::string request; std::string status; };
    ConnectionLimits lim;
    lim.parser.max_body = 10;
    const Case cases[] = {
        {"garbage", "garbage\r\n\r\n", "HTTP/1.1 400 Bad Request\r\n"},
        {"no host", "GET / HTTP/1.1\r\n\r\n", "HTTP/1.1 400 Bad Request\r\n"},
        {"chunked", "POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n", "HTTP/1.1 501 Not Implemented\r\n"},
        {"http2", "GET / HTTP/2.0\r\nHost: h\r\n\r\n", "HTTP/1.1 505 HTTP Version Not Supported\r\n"},
        {"too large", "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 11\r\n\r\n", "HTTP/1.1 413 Payload Too Large\r\n"},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(std::string(c.name));
        SetUp();  // świeża para gniazd
        make(lim);
        calls_ = 0;
        Outcome o;
        const std::string resp = exchange(c.request, &o);
        EXPECT_EQ(resp.rfind(c.status, 0), 0u) << resp;
        EXPECT_NE(resp.find("Connection: close\r\n"), std::string::npos);
        EXPECT_EQ(o, Outcome::Closed);
        EXPECT_EQ(calls_, 0);  // handler nie widział błędnego żądania
        TearDown();
    }
}

TEST_F(ConnectionTest, ThrowingHandlerGives500AndCloses) {
    handler_ = [](const Request&, Response&) { throw std::runtime_error("boom"); };
    make();
    Outcome o;
    const std::string resp = exchange(get("/"), &o);
    EXPECT_EQ(resp.rfind("HTTP/1.1 500 Internal Server Error\r\n", 0), 0u) << resp;
    EXPECT_EQ(o, Outcome::Closed);
}

TEST_F(ConnectionTest, PeerClosingWhileIdleClosesConnection) {
    make();
    ::close(peer_);
    peer_ = -1;
    EXPECT_EQ(conn_->on_readable(), Outcome::Closed);
    EXPECT_EQ(conn_->interest(), 0u);
}

TEST_F(ConnectionTest, PeerClosingDuringPendingWriteClosesConnection) {
    handler_ = [](const Request&, Response& r) { r.set_body_view(big_body()); };
    make();
    ASSERT_GT(::write(peer_, get("/").data(), get("/").size()), 0);
    ASSERT_EQ(conn_->on_readable(), Outcome::Open);
    ASSERT_EQ(conn_->interest(), pe::kWritable);
    ::close(peer_);
    peer_ = -1;
    Outcome o = Outcome::Open;
    for (int i = 0; i < 100 && o == Outcome::Open; ++i) o = conn_->on_writable();  // EPIPE/ECONNRESET
    EXPECT_EQ(o, Outcome::Closed);
}

// ----------------------------------------------------------- timeout i pamięć

TEST_F(ConnectionTest, TimeoutOfIdleConnectionCloses) {
    make();
    EXPECT_EQ(conn_->phase(), Phase::Idle);
    EXPECT_EQ(conn_->on_timeout(), Outcome::Closed);
    EXPECT_EQ(conn_->phase(), Phase::Closed);
}

TEST_F(ConnectionTest, TimeoutMidRequestSends408AndCloses) {
    make();
    const std::string full = get("/slow");
    exchange(std::string_view(full).substr(0, full.size() - 3));
    ASSERT_EQ(conn_->phase(), Phase::ReadingRequest);
    const Outcome o = conn_->on_timeout();
    const std::string resp = drain_peer();
    EXPECT_EQ(resp.rfind("HTTP/1.1 408 Request Timeout\r\n", 0), 0u) << resp;
    EXPECT_NE(resp.find("Connection: close\r\n"), std::string::npos);
    EXPECT_EQ(o, Outcome::Closed);
    EXPECT_EQ(calls_, 0);
}

TEST_F(ConnectionTest, TimeoutWhileWritingClosesWithoutMoreOutput) {
    handler_ = [](const Request&, Response& r) { r.set_body_view(big_body()); };
    make();
    ASSERT_GT(::write(peer_, get("/").data(), get("/").size()), 0);
    ASSERT_EQ(conn_->on_readable(), Outcome::Open);
    ASSERT_EQ(conn_->phase(), Phase::WritingResponse);
    EXPECT_EQ(conn_->on_timeout(), Outcome::Closed);
}

TEST_F(ConnectionTest, ReadBufferShrinksAfterLargeRequest) {
    handler_ = [this](const Request&, Response& resp) {
        ++calls_;
        resp.set_body("ok");
    };
    ConnectionLimits lim;
    lim.initial_read_buffer = 64;
    lim.shrink_threshold = 1024;
    make(lim);
    const std::string body = pattern(20 * 1024);
    const std::string req = "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: " + std::to_string(body.size()) +
                            "\r\n\r\n" + body;
    const std::string resp = exchange(req);
    EXPECT_EQ(kBody(resp), "ok");
    EXPECT_EQ(conn_->phase(), Phase::Idle);
    EXPECT_EQ(conn_->read_buffer_capacity(), 64u);  // wróciło do początkowego rozmiaru
}

TEST_F(ConnectionTest, DestructorClosesFd) {
    make();
    conn_.reset();
    EXPECT_TRUE(peer_sees_eof());
}
