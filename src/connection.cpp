// Napisane z pomocą AI (Claude).
// Weryfikacja: testy jednostkowe (tests/connection_test.cpp) na socketpair,
// build Debug z ASan/UBSan oraz TSan.
#include "httpd/connection.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <utility>

#include "httpd/poller.hpp"

namespace httpd {

namespace {

struct StatusInfo {
    int code;
    std::string_view reason;
    std::string_view body;  // krótkie body dla odpowiedzi błędów generowanych przez serwer
};

constexpr StatusInfo kStatuses[] = {
    {200, "OK", "OK\n"},
    {400, "Bad Request", "Bad Request\n"},
    {404, "Not Found", "Not Found\n"},
    {408, "Request Timeout", "Request Timeout\n"},
    {413, "Payload Too Large", "Payload Too Large\n"},
    {414, "URI Too Long", "URI Too Long\n"},
    {431, "Request Header Fields Too Large", "Request Header Fields Too Large\n"},
    {500, "Internal Server Error", "Internal Server Error\n"},
    {501, "Not Implemented", "Not Implemented\n"},
    {505, "HTTP Version Not Supported", "HTTP Version Not Supported\n"},
};

const StatusInfo& status_info(int code) {
    static constexpr StatusInfo kUnknown{0, "Unknown", "\n"};
    for (const auto& s : kStatuses) {
        if (s.code == code) return s;
    }
    return kUnknown;
}

void append_uint(std::string& out, std::size_t v) {
    char tmp[24];
    const auto res = std::to_chars(tmp, tmp + sizeof tmp, v);
    out.append(tmp, res.ptr);
}

}  // namespace

// ------------------------------------------------------------------ Response

void Response::set_body(std::string body) {
    owned_ = std::move(body);
    body_ = owned_;
}

void Response::set_body_view(std::string_view body) {
    owned_.clear();
    body_ = body;
}

void Response::reset() {
    status = http_status::kOk;
    content_type = "text/plain";
    owned_.clear();
    body_ = {};
}

// ---------------------------------------------------------------- Connection

Connection::Connection(int fd, const Handler& handler, ConnectionLimits limits)
    : fd_(fd),
      handler_(handler),
      limits_(limits),
      // Najgorszy przypadek jednego żądania: request line + nagłówki + body + CRLF-y.
      max_buffer_(limits.parser.max_request_line + limits.parser.max_header_bytes + limits.parser.max_body + 16),
      parser_(limits.parser),
      buf_(std::max<std::size_t>(limits.initial_read_buffer, 1)) {
    head_.reserve(256);
    // Błędy ignorowane celowo: np. TCP_NODELAY nie istnieje dla AF_UNIX (testy).
    const int fl = ::fcntl(fd_, F_GETFL);
    if (fl >= 0) ::fcntl(fd_, F_SETFL, fl | O_NONBLOCK);
    const int one = 1;
    ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

Connection::~Connection() {
    if (fd_ >= 0) ::close(fd_);
}

std::uint32_t Connection::interest() const noexcept {
    switch (state_) {
        case State::Reading: return poll_event::kReadable;
        case State::Writing: return poll_event::kWritable;
        case State::Closed: break;
    }
    return 0;
}

Phase Connection::phase() const noexcept {
    switch (state_) {
        case State::Closed: return Phase::Closed;
        case State::Writing: return Phase::WritingResponse;
        case State::Reading: break;
    }
    return len_ > parse_off_ ? Phase::ReadingRequest : Phase::Idle;
}

Outcome Connection::close_now() noexcept {
    state_ = State::Closed;
    return Outcome::Closed;
}

Outcome Connection::on_readable() {
    if (state_ == State::Closed) return Outcome::Closed;
    // Backpressure: dopóki odpowiedź nie wyszła, nie czytamy nowych danych.
    if (state_ == State::Writing) return Outcome::Open;

    if (len_ == buf_.size()) {
        if (buf_.size() >= max_buffer_) {
            // Nieosiągalne przy limitach parsera (zerwałby wcześniej); zabezpieczenie.
            start_error(http_status::kBadRequest);
            return advance();
        }
        // Realokacja bezpieczna: parser zachowuje stan względem POCZĄTKU żądania,
        // a Request jest wypełniany dopiero przy Complete.
        buf_.resize(std::min(buf_.size() * 2, max_buffer_));
    }

    for (;;) {
        const ssize_t n = ::read(fd_, buf_.data() + len_, buf_.size() - len_);
        if (n > 0) {
            len_ += static_cast<std::size_t>(n);
            break;
        }
        if (n == 0) return close_now();  // peer zamknął połączenie
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return Outcome::Open;
        return close_now();
    }
    return advance();
}

Outcome Connection::on_writable() {
    if (state_ == State::Closed) return Outcome::Closed;
    if (state_ != State::Writing) return Outcome::Open;
    return advance();
}

Outcome Connection::on_timeout() {
    switch (phase()) {
        case Phase::Closed: return Outcome::Closed;
        case Phase::Idle:
        case Phase::WritingResponse: return close_now();
        case Phase::ReadingRequest:
            start_error(http_status::kRequestTimeout);
            parse_off_ = len_;  // resztę niedokończonego żądania porzucamy
            return advance();
    }
    return close_now();
}

Outcome Connection::advance() {
    for (;;) {
        if (state_ == State::Writing) {
            switch (flush()) {
                case FlushResult::Error: return close_now();
                case FlushResult::WouldBlock: return Outcome::Open;  // interest() == kWritable
                case FlushResult::Done: break;
            }
            // Odpowiedź w całości wysłana.
            if (close_after_write_) return close_now();
            state_ = State::Reading;
            compact_idle();  // jedyny moment kompaktowania: parser świeży, nic nie wskazuje w bufor
        }

        // Przetwarzamy to, co już jest w buforze (pipelining). Gniazdo może być puste,
        // więc poller nie zgłosi nowego zdarzenia: nie wolno czekać na on_readable().
        if (len_ == parse_off_) return Outcome::Open;

        const std::span<const char> in(buf_.data() + parse_off_, len_ - parse_off_);
        const ParseResult r = parser_.parse(in, request_);
        switch (r.status) {
            case ParseStatus::NeedMore:
                return Outcome::Open;
            case ParseStatus::Complete:
                parse_off_ += r.consumed;
                handle_request();
                break;
            case ParseStatus::Error:
                start_error(r.http_error);
                parse_off_ = len_;
                break;
        }
    }
}

void Connection::handle_request() {
    response_.reset();
    bool ok = true;
    try {
        handler_(request_, response_);
    } catch (...) {
        ok = false;
    }
    if (!ok) {
        const StatusInfo& info = status_info(http_status::kInternalServerError);
        response_.reset();
        response_.status = info.code;
        response_.set_body_view(info.body);
    }
    begin_response(ok && request_.keep_alive, request_.method == "HEAD");
}

void Connection::start_error(int status) {
    const StatusInfo& info = status_info(status);
    response_.reset();
    response_.status = status;
    response_.set_body_view(info.body);
    begin_response(/*keep_alive=*/false, /*head_only=*/false);
}

void Connection::begin_response(bool keep_alive, bool head_only) {
    const StatusInfo& info = status_info(response_.status);
    head_.clear();
    head_ += "HTTP/1.1 ";
    append_uint(head_, static_cast<std::size_t>(response_.status));
    head_ += ' ';
    head_ += info.reason;
    head_ += "\r\nContent-Type: ";
    head_ += response_.content_type;
    head_ += "\r\nContent-Length: ";
    append_uint(head_, response_.body().size());  // także dla HEAD: długość, której NIE wysyłamy
    head_ += keep_alive ? "\r\nConnection: keep-alive\r\n\r\n" : "\r\nConnection: close\r\n\r\n";

    send_body_ = !head_only;
    sent_ = 0;
    total_ = head_.size() + (send_body_ ? response_.body().size() : 0);
    close_after_write_ = !keep_alive;
    state_ = State::Writing;
}

Connection::FlushResult Connection::flush() {
    const std::string_view body = send_body_ ? response_.body() : std::string_view{};
    const std::size_t head_size = head_.size();

    while (sent_ < total_) {
        // Scatter-gather: nagłówki i body z dwóch osobnych miejsc, bez kopiowania.
        iovec iov[2];
        int cnt = 0;
        if (sent_ < head_size) {
            iov[cnt].iov_base = const_cast<char*>(head_.data()) + sent_;
            iov[cnt].iov_len = head_size - sent_;
            ++cnt;
        }
        const std::size_t body_off = sent_ > head_size ? sent_ - head_size : 0;
        if (body.size() > body_off) {
            iov[cnt].iov_base = const_cast<char*>(body.data()) + body_off;
            iov[cnt].iov_len = body.size() - body_off;
            ++cnt;
        }

        const ssize_t n = ::writev(fd_, iov, cnt);
        if (n > 0) {
            sent_ += static_cast<std::size_t>(n);  // częściowy zapis: offset, pętla spróbuje dalej
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return FlushResult::WouldBlock;
        if (n == 0) return FlushResult::WouldBlock;  // nie powinno się zdarzyć; unikamy kręcenia się w kółko
        return FlushResult::Error;                   // EPIPE, ECONNRESET, ...
    }
    return FlushResult::Done;
}

void Connection::compact_idle() {
    if (parse_off_ >= len_) {
        len_ = 0;
    } else if (parse_off_ > 0) {
        // Początek następnego, jeszcze nieparsowanego żądania. Parser jest świeży.
        std::memmove(buf_.data(), buf_.data() + parse_off_, len_ - parse_off_);
        len_ -= parse_off_;
    }
    parse_off_ = 0;

    // Po jednym dużym żądaniu nie trzymamy bufora na zawsze (połączenia keep-alive żyją długo).
    const std::size_t initial = std::max<std::size_t>(limits_.initial_read_buffer, 1);
    if (len_ == 0 && buf_.size() > limits_.shrink_threshold) {
        std::vector<char>(initial).swap(buf_);
    }
}

}  // namespace httpd
